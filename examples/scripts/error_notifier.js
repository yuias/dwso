// Error notification script
// Logs detailed error information

dwso.on('error', function(e) {
    dwso.log('Download failed: ' + e.url);
    dwso.log('Error: ' + e.error);
    dwso.log('Retry count: ' + e.retryCount);

    // Could integrate with external notification systems here
    // For now, just log to console
    return true;
});
