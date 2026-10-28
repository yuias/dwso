fn main() {
    // Hand-parsed until the full command line is introduced.
    match std::env::args().nth(1).as_deref() {
        Some("--version" | "-V") => {
            println!("dwso {} ({})", env!("CARGO_PKG_VERSION"), env!("GIT_HASH"));
        }
        _ => {
            eprintln!("usage: dwso --version");
            std::process::exit(2);
        }
    }
}
