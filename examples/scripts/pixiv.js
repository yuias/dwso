// Pixiv Download Helper
// The image server of pixiv answers only requests that name pixiv as their Referer.

function addReferer(e) {
    e.headers['Referer'] = 'https://www.pixiv.net/';
    dwso.log('Referer set for ' + e.url);
    return true;
}

// The filters match the domain and its subdomains as the host of the URL, not a URL that has the name elsewhere.
dwso.on('beforeRequest', addReferer, String.raw`(?i)^https?://([^/?#\\]*[.@])?pixiv\.net(:\d+)?([/?#]|$)`);
dwso.on('beforeRequest', addReferer, String.raw`(?i)^https?://([^/?#\\]*[.@])?pximg\.net(:\d+)?([/?#]|$)`);
