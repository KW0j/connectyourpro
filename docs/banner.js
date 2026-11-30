// Insert the provider tag during parsing so its synchronous iframe embed runs in place.
(() => {
  const script = document.currentScript;
  const slot = script.parentElement;
  const article = script.dataset.placement === "article";
  const desktop = slot.clientWidth >= 728;
  let unit;

  if (article) {
    unit = { key: "5bf3d3f75388c55232d592905f1f78e3", width: 300, height: 250 };
  } else if (desktop) {
    unit = { key: "41e9c03991d636acb01545dad9a6ee71", width: 728, height: 90 };
  } else {
    unit = { key: "59b925d4241800e30d913dc5c88a750d", width: 320, height: 50 };
  }

  slot.dataset.format = article ? "article" : "header";
  if (slot.clientWidth < unit.width) {
    delete slot.dataset.format;
    return;
  }

  const url = !article && desktop
    ? "https://www.highperformanceformat.com/" + unit.key + "/invoke.js"
    : "https://bellnewyork.org/22/" + unit.key;
  window.atOptions = { ...unit, format: "iframe", params: {} };
  document.write('<script data-cfasync="false" src="' + url + '"></script>');
})();
