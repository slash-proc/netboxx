// Light or dark. The server knows the choice and sends each page in it; here it only changes the page that is open.
function keepTheme(theme) {
  document.documentElement.dataset.theme = theme;
  const form = document.querySelector('form.theme');
  if (form) return fetch(form.action, { method: 'POST', body: new URLSearchParams({ csrf: form.elements.csrf.value, theme }), credentials: 'same-origin', keepalive: true });
}
