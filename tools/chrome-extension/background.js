// Service worker for the "Add to dwso" extension.
//
// It registers the context menu items, sends the chosen URL to dwso-bridge
// over Native Messaging and shows a notification when sending fails.

const NATIVE_HOST = "com.dwso.bridge";

// dwso accepts only these schemes; anything else is rejected before sending.
const ALLOWED_PROTOCOLS = new Set(["http:", "https:", "ftp:", "ftps:"]);

const MENU_ITEMS = [
  { id: "dwso-add-link", title: "Add link to dwso", contexts: ["link"] },
  { id: "dwso-add-page", title: "Add this page to dwso", contexts: ["page"] },
  { id: "dwso-add-image", title: "Add image to dwso", contexts: ["image"] },
  { id: "dwso-add-video", title: "Add video to dwso", contexts: ["video"] },
  { id: "dwso-add-audio", title: "Add audio to dwso", contexts: ["audio"] },
  { id: "dwso-add-selection", title: "Add selected URL to dwso", contexts: ["selection"] },
];

// A 1x1 transparent PNG. Chrome requires an icon for basic notifications, and
// this avoids shipping an image file.
const NOTIFICATION_ICON =
  "data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mNkYAAAAAYAAjCB0C8AAAAASUVORK5CYII=";

chrome.runtime.onInstalled.addListener(() => {
  // Recreate the items so an upgrade never leaves stale ones behind.
  chrome.contextMenus.removeAll(() => {
    for (const item of MENU_ITEMS) {
      chrome.contextMenus.create(item);
    }
  });
});

chrome.contextMenus.onClicked.addListener((info) => {
  const url = pickUrl(info);
  if (!url) {
    notify("dwso", "No URL found in this context.");
    return;
  }
  if (!isSupported(url)) {
    notify("dwso", "Only http, https, ftp and ftps URLs can be added.");
    return;
  }
  sendUrl(url);
});

function pickUrl(info) {
  switch (info.menuItemId) {
    case "dwso-add-link":
      return info.linkUrl;
    case "dwso-add-page":
      return info.pageUrl;
    case "dwso-add-image":
    case "dwso-add-video":
    case "dwso-add-audio":
      return info.srcUrl || info.linkUrl;
    case "dwso-add-selection":
      // Highlighted prose that is not a URL is ignored.
      return parseUrl((info.selectionText || "").trim());
    default:
      return info.linkUrl || info.srcUrl || info.pageUrl;
  }
}

function parseUrl(text) {
  try {
    return new URL(text).toString();
  } catch {
    return null;
  }
}

function isSupported(url) {
  try {
    return ALLOWED_PROTOCOLS.has(new URL(url).protocol);
  } catch {
    return false;
  }
}

// sendNativeMessage starts dwso-bridge for each click and lets it exit
// afterwards, so no process stays alive between occasional clicks.
function sendUrl(url) {
  chrome.runtime.sendNativeMessage(NATIVE_HOST, { type: "add_url", url }, (response) => {
    const error = chrome.runtime.lastError;
    if (error) {
      notify("dwso: bridge unavailable", describeLaunchError(error.message));
    } else if (!response) {
      notify("dwso: no response", "dwso-bridge returned no message.");
    } else if (response.type === "ok") {
      // Success is silent; only failures need the user's attention.
    } else if (response.type === "error") {
      // Includes "dwso is not running" when no dwso instance answers.
      notify("dwso: error", response.message || "Unknown error");
    } else {
      notify("dwso", `Unexpected response: ${response.type}`);
    }
  });
}

function describeLaunchError(message = "") {
  if (message.includes("not found")) {
    return "The native host is not installed. Run: dwso bridge install --extension-id " +
      chrome.runtime.id;
  }
  if (message.includes("forbidden")) {
    return "The native host does not allow this extension. Run: dwso bridge install --extension-id " +
      chrome.runtime.id;
  }
  return message || "Unknown error";
}

function notify(title, message) {
  chrome.notifications.create({
    type: "basic",
    iconUrl: NOTIFICATION_ICON,
    title,
    message: String(message).slice(0, 500),
  });
}
