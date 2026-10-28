//! Circuit breaker for HTTP requests.
//!
//! Prevents repeated failed requests to unavailable servers by tracking
//! failures per domain and temporarily blocking requests.

use std::collections::HashMap;
use std::fmt;
use std::sync::{Arc, RwLock};
use std::time::{Duration, Instant};

/// Source of the current time. Tests replace it so the 60 s cooldown and the
/// 300 s success reset need no real waiting.
pub type Clock = Arc<dyn Fn() -> Instant + Send + Sync>;

/// Circuit breaker state
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum CircuitState {
    /// Normal operation, requests allowed
    Closed,
    /// Requests blocked due to repeated failures
    Open,
    /// Testing if service recovered (single request allowed)
    HalfOpen,
}

/// Per-domain circuit state
#[derive(Debug)]
struct DomainCircuit {
    state: CircuitState,
    /// Consecutive failure count
    failures: u32,
    /// Time when circuit was opened (for cooldown)
    opened_at: Option<Instant>,
    /// Last successful request time
    last_success: Option<Instant>,
    /// Whether a half-open probe request is already in flight. Ensures only a
    /// single trial request is admitted while recovering.
    probe_in_flight: bool,
}

impl Default for DomainCircuit {
    fn default() -> Self {
        Self {
            state: CircuitState::Closed,
            failures: 0,
            opened_at: None,
            last_success: None,
            probe_in_flight: false,
        }
    }
}

/// Configuration for circuit breaker behavior
#[derive(Debug, Clone)]
pub struct CircuitBreakerConfig {
    /// Number of consecutive failures before opening circuit
    pub failure_threshold: u32,
    /// Time to wait before trying again (half-open state)
    pub cooldown_duration: Duration,
    /// Time after which a closed circuit resets failure count
    pub success_reset_duration: Duration,
}

impl Default for CircuitBreakerConfig {
    fn default() -> Self {
        Self {
            failure_threshold: 5,
            cooldown_duration: Duration::from_secs(60),
            success_reset_duration: Duration::from_secs(300),
        }
    }
}

/// Circuit breaker for managing per-domain request states
pub struct CircuitBreaker {
    config: CircuitBreakerConfig,
    clock: Clock,
    circuits: RwLock<HashMap<String, DomainCircuit>>,
}

impl fmt::Debug for CircuitBreaker {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.debug_struct("CircuitBreaker")
            .field("config", &self.config)
            .field("circuits", &self.circuits)
            .finish_non_exhaustive()
    }
}

impl CircuitBreaker {
    /// Create a new circuit breaker with default configuration
    pub fn new() -> Self {
        Self::with_config(CircuitBreakerConfig::default())
    }

    /// Create a new circuit breaker with custom configuration
    pub fn with_config(config: CircuitBreakerConfig) -> Self {
        Self::with_clock(config, Arc::new(Instant::now))
    }

    /// Create a circuit breaker that reads time from `clock`
    pub fn with_clock(config: CircuitBreakerConfig, clock: Clock) -> Self {
        Self {
            config,
            clock,
            circuits: RwLock::new(HashMap::new()),
        }
    }

    /// Check if requests to a domain are allowed
    ///
    /// Returns the current circuit state for the domain
    pub fn can_request(&self, domain: &str) -> CircuitState {
        let now = (self.clock)();
        let mut circuits = self.circuits.write().unwrap_or_else(|e| e.into_inner());
        let circuit = circuits.entry(domain.to_string()).or_default();

        match circuit.state {
            CircuitState::Closed => CircuitState::Closed,
            CircuitState::Open => {
                // Check if cooldown has elapsed
                if let Some(opened_at) = circuit.opened_at {
                    if now.duration_since(opened_at) >= self.config.cooldown_duration {
                        // Transition to half-open and admit exactly one probe.
                        circuit.state = CircuitState::HalfOpen;
                        circuit.probe_in_flight = true;
                        tracing::info!(
                            domain = domain,
                            "circuit transitioning to half-open (testing recovery)"
                        );
                        CircuitState::HalfOpen
                    } else {
                        CircuitState::Open
                    }
                } else {
                    CircuitState::Open
                }
            }
            CircuitState::HalfOpen => {
                // Only one trial request is allowed while recovering; block
                // concurrent callers until the probe resolves.
                if circuit.probe_in_flight {
                    CircuitState::Open
                } else {
                    circuit.probe_in_flight = true;
                    CircuitState::HalfOpen
                }
            }
        }
    }

    /// Record a successful request to a domain
    pub fn record_success(&self, domain: &str) {
        let now = (self.clock)();
        let mut circuits = self.circuits.write().unwrap_or_else(|e| e.into_inner());
        let circuit = circuits.entry(domain.to_string()).or_default();

        circuit.failures = 0;
        circuit.last_success = Some(now);

        if circuit.state == CircuitState::HalfOpen {
            tracing::info!(domain = domain, "circuit closed (service recovered)");
        }

        circuit.state = CircuitState::Closed;
        circuit.opened_at = None;
        circuit.probe_in_flight = false;
    }

    /// Give back the half-open probe slot when the probe ended without a
    /// verdict (paused or cancelled). Otherwise the flag would stay set and
    /// block the domain until a restart. Changes no count or state.
    pub fn release_probe(&self, domain: &str) {
        let mut circuits = self.circuits.write().unwrap_or_else(|e| e.into_inner());
        if let Some(circuit) = circuits.get_mut(domain)
            && circuit.state == CircuitState::HalfOpen
        {
            circuit.probe_in_flight = false;
        }
    }

    /// Record a failed request to a domain
    ///
    /// Returns true if the circuit was just opened
    pub fn record_failure(&self, domain: &str) -> bool {
        let now = (self.clock)();
        let mut circuits = self.circuits.write().unwrap_or_else(|e| e.into_inner());
        let circuit = circuits.entry(domain.to_string()).or_default();

        // Reset failure count if enough time has passed since last success
        if let Some(last_success) = circuit.last_success
            && now.duration_since(last_success) > self.config.success_reset_duration
        {
            circuit.failures = 0;
        }

        circuit.failures += 1;

        // If in half-open state and failed, go back to open
        if circuit.state == CircuitState::HalfOpen {
            circuit.state = CircuitState::Open;
            circuit.opened_at = Some(now);
            circuit.probe_in_flight = false;
            tracing::warn!(domain = domain, "circuit re-opened (recovery test failed)");
            return true;
        }

        // Check if we should open the circuit
        if circuit.state == CircuitState::Closed
            && circuit.failures >= self.config.failure_threshold
        {
            circuit.state = CircuitState::Open;
            circuit.opened_at = Some(now);
            tracing::warn!(
                domain = domain,
                failures = circuit.failures,
                "circuit opened after consecutive failures"
            );
            return true;
        }

        false
    }

    /// Get the current state and failure count for a domain
    pub fn get_status(&self, domain: &str) -> (CircuitState, u32) {
        let circuits = self.circuits.read().unwrap_or_else(|e| e.into_inner());
        circuits
            .get(domain)
            .map(|c| (c.state, c.failures))
            .unwrap_or((CircuitState::Closed, 0))
    }

    /// Check if a domain's circuit is open (requests blocked)
    pub fn is_open(&self, domain: &str) -> bool {
        self.can_request(domain) == CircuitState::Open
    }

    /// Reset circuit for a domain
    pub fn reset(&self, domain: &str) {
        let mut circuits = self.circuits.write().unwrap_or_else(|e| e.into_inner());
        circuits.remove(domain);
        tracing::debug!(domain = domain, "circuit reset");
    }

    /// Clear all circuits
    pub fn clear_all(&self) {
        let mut circuits = self.circuits.write().unwrap_or_else(|e| e.into_inner());
        circuits.clear();
        tracing::debug!("all circuits cleared");
    }

    /// Get list of domains with open circuits
    pub fn get_open_circuits(&self) -> Vec<String> {
        let circuits = self.circuits.read().unwrap_or_else(|e| e.into_inner());
        circuits
            .iter()
            .filter(|(_, c)| c.state == CircuitState::Open)
            .map(|(domain, _)| domain.clone())
            .collect()
    }
}

impl Default for CircuitBreaker {
    fn default() -> Self {
        Self::new()
    }
}

/// Extract domain from URL for circuit breaker tracking
pub fn extract_domain(url: &str) -> Option<String> {
    url::Url::parse(url)
        .ok()
        .and_then(|u| u.host_str().map(String::from))
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::Mutex;

    /// A clock that only moves when the test advances it.
    struct ManualClock {
        start: Instant,
        offset: Mutex<Duration>,
    }

    impl ManualClock {
        fn new() -> Arc<Self> {
            Arc::new(Self {
                start: Instant::now(),
                offset: Mutex::new(Duration::ZERO),
            })
        }

        fn advance(&self, by: Duration) {
            *self.offset.lock().unwrap() += by;
        }

        fn clock(self: &Arc<Self>) -> Clock {
            let this = Arc::clone(self);
            Arc::new(move || this.start + *this.offset.lock().unwrap())
        }
    }

    fn breaker_with_clock(config: CircuitBreakerConfig) -> (CircuitBreaker, Arc<ManualClock>) {
        let time = ManualClock::new();
        (CircuitBreaker::with_clock(config, time.clock()), time)
    }

    #[test]
    fn test_circuit_starts_closed() {
        let breaker = CircuitBreaker::new();
        assert_eq!(breaker.can_request("example.com"), CircuitState::Closed);
    }

    #[test]
    fn test_circuit_opens_after_default_threshold() {
        let breaker = CircuitBreaker::new();

        for _ in 0..4 {
            assert!(!breaker.record_failure("domain1.com"));
        }
        assert_eq!(breaker.can_request("domain1.com"), CircuitState::Closed);

        assert!(breaker.record_failure("domain1.com"));
        assert_eq!(breaker.can_request("domain1.com"), CircuitState::Open);

        // Another domain is unaffected.
        assert_eq!(breaker.can_request("domain2.com"), CircuitState::Closed);
    }

    #[test]
    fn test_success_resets_failures() {
        let config = CircuitBreakerConfig {
            failure_threshold: 3,
            ..Default::default()
        };
        let breaker = CircuitBreaker::with_config(config);

        breaker.record_failure("example.com");
        breaker.record_failure("example.com");
        breaker.record_success("example.com");

        let (state, failures) = breaker.get_status("example.com");
        assert_eq!(state, CircuitState::Closed);
        assert_eq!(failures, 0);
    }

    #[test]
    fn test_extract_domain() {
        assert_eq!(
            extract_domain("https://example.com/path"),
            Some("example.com".to_string())
        );
        assert_eq!(
            extract_domain("http://sub.example.com:8080/path"),
            Some("sub.example.com".to_string())
        );
        assert_eq!(extract_domain("not-a-url"), None);
    }

    #[test]
    fn test_half_open_admits_single_probe() {
        let (breaker, time) = breaker_with_clock(CircuitBreakerConfig {
            failure_threshold: 1,
            ..Default::default()
        });

        breaker.record_failure("ex.com"); // opens immediately (threshold 1)

        // Still cooling down one second before the 60 s cooldown ends.
        time.advance(Duration::from_secs(59));
        assert_eq!(breaker.can_request("ex.com"), CircuitState::Open);

        // The first check after the cooldown admits a single probe...
        time.advance(Duration::from_secs(1));
        assert_eq!(breaker.can_request("ex.com"), CircuitState::HalfOpen);
        // ...and concurrent callers are blocked while the probe is in flight.
        assert_eq!(breaker.can_request("ex.com"), CircuitState::Open);

        // Once the probe succeeds the circuit closes and resets the flag.
        breaker.record_success("ex.com");
        assert_eq!(breaker.can_request("ex.com"), CircuitState::Closed);
    }

    #[test]
    fn test_released_probe_lets_the_next_caller_probe() {
        let (breaker, time) = breaker_with_clock(CircuitBreakerConfig {
            failure_threshold: 1,
            ..Default::default()
        });
        breaker.record_failure("ex.com");
        time.advance(Duration::from_secs(60));
        assert_eq!(breaker.can_request("ex.com"), CircuitState::HalfOpen);
        assert_eq!(breaker.can_request("ex.com"), CircuitState::Open);

        breaker.release_probe("ex.com");
        assert_eq!(breaker.can_request("ex.com"), CircuitState::HalfOpen);
        assert_eq!(breaker.get_status("ex.com").1, 1);

        // Releasing a closed or unknown circuit changes nothing.
        breaker.release_probe("other.com");
        assert_eq!(breaker.can_request("other.com"), CircuitState::Closed);
    }

    #[test]
    fn test_failed_probe_reopens_for_another_cooldown() {
        let (breaker, time) = breaker_with_clock(CircuitBreakerConfig {
            failure_threshold: 1,
            ..Default::default()
        });
        breaker.record_failure("ex.com");
        time.advance(Duration::from_secs(60));
        assert_eq!(breaker.can_request("ex.com"), CircuitState::HalfOpen);

        // The probe fails: the circuit re-opens and reports it.
        assert!(breaker.record_failure("ex.com"));
        assert_eq!(breaker.get_status("ex.com").0, CircuitState::Open);

        // A new cooldown starts from the failed probe, not the first opening.
        time.advance(Duration::from_secs(59));
        assert_eq!(breaker.can_request("ex.com"), CircuitState::Open);
        time.advance(Duration::from_secs(1));
        assert_eq!(breaker.can_request("ex.com"), CircuitState::HalfOpen);
    }

    #[test]
    fn test_failures_reset_after_success_age() {
        let (breaker, time) = breaker_with_clock(CircuitBreakerConfig::default());
        for _ in 0..4 {
            breaker.record_failure("ex.com");
        }
        breaker.record_success("ex.com");
        for _ in 0..3 {
            breaker.record_failure("ex.com");
        }

        // Exactly 300 s after the success the count is kept...
        time.advance(Duration::from_secs(300));
        assert!(!breaker.record_failure("ex.com"));
        assert_eq!(breaker.get_status("ex.com"), (CircuitState::Closed, 4));

        // ...and past 300 s it starts again from this failure.
        time.advance(Duration::from_secs(1));
        assert!(!breaker.record_failure("ex.com"));
        assert_eq!(breaker.get_status("ex.com"), (CircuitState::Closed, 1));
    }

    #[test]
    fn test_get_open_circuits() {
        let config = CircuitBreakerConfig {
            failure_threshold: 1,
            ..Default::default()
        };
        let breaker = CircuitBreaker::with_config(config);

        breaker.record_failure("fail1.com");
        breaker.record_failure("fail2.com");
        breaker.record_success("success.com");

        let open = breaker.get_open_circuits();
        assert_eq!(open.len(), 2);
        assert!(open.contains(&"fail1.com".to_string()));
        assert!(open.contains(&"fail2.com".to_string()));
    }
}
