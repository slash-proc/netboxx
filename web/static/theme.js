// Runs before first paint so a saved theme does not flash.
const saved = localStorage.getItem('theme');
if (saved) document.documentElement.dataset.theme = saved;
