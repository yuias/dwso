// The state table of the mock and the code that applies it.
//
// A page is opened with a state in its URL hash, for example
// `main.html#theme=light&dialog=add`. For every key of the table, this script
// sets `data-<key>` on <html> (`data-dialog="add"`), so the styles can follow
// it. A part of a page that belongs to some states carries
// `data-when-<key>="<value> [<value> ...]"`; a part that every other state
// shows carries `data-unless-<key>="<value> ..."`. The script sets `hidden` on
// the parts that do not match. A row that is selected only in some states
// carries `data-select-<key>="<value> ..."`; the script sets aria-selected on
// it while one of those values is current.
//
// The first value of a key is its default. A key or value that is not listed
// falls back to the default. The table is valid JSON between the two marker
// lines, one key per line, so gui_mock.rs can read it as text.

// BEGIN STATES
const STATES = {
  "*": {
    "theme": ["dark", "light"],
    "density": ["compact", "comfortable"]
  },
  "gallery.html": {},
  "index.html": {},
  "main.html": {
    "view": ["folder", "history", "empty"],
    "lower": ["shown", "details", "log", "hidden"],
    "drag": ["none", "row", "list"],
    "dialog": ["none", "add", "add-range", "preview", "preview-loading", "preview-failed", "edit", "edit-many", "delete", "delete-folder-tasks", "close-ask", "shortcuts", "about"],
    "menu": ["none", "file", "edit", "view", "run", "help", "row", "folder", "history"],
    "notice": ["none", "info", "error"]
  },
  "settings.html": {
    "tab": ["general", "downloads", "scripts", "folders", "appearance"],
    "state": ["normal", "error", "delete-folder"]
  }
};
// END STATES

(function () {
  const root = document.documentElement;
  const page = location.pathname.split('/').pop() || 'index.html';
  const keys = Object.assign({}, STATES['*'], STATES[page]);

  function capitalised(word) {
    return word.charAt(0).toUpperCase() + word.slice(1);
  }

  function apply() {
    const asked = new URLSearchParams(location.hash.slice(1));
    const current = {};
    for (const [key, values] of Object.entries(keys)) {
      const value = asked.get(key);
      current[key] = values.includes(value) ? value : values[0];
      root.dataset[key] = current[key];
    }

    const selector = Object.keys(keys)
      .map((key) => `[data-when-${key}], [data-unless-${key}]`)
      .join(', ');
    for (const element of document.querySelectorAll(selector)) {
      // A part with conditions on several keys is shown only if all of them hold
      element.hidden = !Object.keys(keys).every((key) => {
        const when = element.dataset['when' + capitalised(key)];
        const unless = element.dataset['unless' + capitalised(key)];
        return (
          (when === undefined || when.split(' ').includes(current[key])) &&
          (unless === undefined || !unless.split(' ').includes(current[key]))
        );
      });
    }

    const selecting = Object.keys(keys)
      .map((key) => `[data-select-${key}]`)
      .join(', ');
    for (const element of document.querySelectorAll(selecting)) {
      const selected = Object.keys(keys).some((key) => {
        const when = element.dataset['select' + capitalised(key)];
        return when !== undefined && when.split(' ').includes(current[key]);
      });
      if (selected) {
        element.setAttribute('aria-selected', 'true');
      } else {
        element.removeAttribute('aria-selected');
      }
    }
  }

  apply();
  document.addEventListener('DOMContentLoaded', apply);
  window.addEventListener('hashchange', apply);

  // T switches the theme on any page, to compare the two without editing the URL
  document.addEventListener('keydown', function (event) {
    if (event.key.toLowerCase() !== 't' || event.ctrlKey || event.altKey || event.metaKey) {
      return;
    }
    if (/^(INPUT|SELECT|TEXTAREA)$/.test(event.target.tagName)) {
      return;
    }
    const params = new URLSearchParams(location.hash.slice(1));
    params.set('theme', root.dataset.theme === 'dark' ? 'light' : 'dark');
    location.hash = params.toString();
  });
})();
