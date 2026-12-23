// Racks: device images, names or both, remembered. Pictures: a viewer.
const show = (how) => {
  document.documentElement.classList.toggle("show-images", how === "images");
  document.documentElement.classList.toggle("show-labels", how === "labels");
  for (const b of document.querySelectorAll("[data-rack-show] button")) b.setAttribute("aria-pressed", String(b.value === how));
};
const shown = () => localStorage.getItem("rack-show") || "both";
show(shown());
document.addEventListener("htmx:load", () => show(shown()));

document.addEventListener("click", (event) => {
  const button = event.target.closest("[data-rack-show] button");
  if (button) {
    localStorage.setItem("rack-show", button.value);
    return show(button.value);
  }
  const link = event.target.closest("a[data-view]");
  if (!link || event.ctrlKey || event.metaKey || event.shiftKey || event.button) return;
  event.preventDefault();
  const all = [...document.querySelectorAll("a[data-view]")], box = document.createElement("dialog"), image = document.createElement("img"), name = document.createElement("p");
  let at = all.indexOf(link);
  const turn = (by) => {
    at = (at + by + all.length) % all.length;
    image.src = all[at].href;
    image.alt = name.textContent = all[at].dataset.view;
  };
  box.className = "viewer";
  box.append(image, name);
  box.addEventListener("click", () => box.close());
  box.addEventListener("close", () => { box.remove(); link.focus(); });
  box.addEventListener("keydown", (e) => { if (e.key === "ArrowRight") turn(1); if (e.key === "ArrowLeft") turn(-1); });
  turn(0);
  document.body.append(box);
  box.showModal();
});
