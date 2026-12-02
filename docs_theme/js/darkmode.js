(() => {
    const key = "mkdocs-colormode";
    const choices = ["auto", "light", "dark"];
    const system = window.matchMedia("(prefers-color-scheme: dark)");
    const buttons = [...document.querySelectorAll("[data-bs-theme-value]")];
    const icon = document.querySelector("#theme-menu > i");
    const root = document.documentElement;
    let mode = root.dataset.bsTheme;

    function apply() {
        root.dataset.bsTheme = mode === "auto" ? (system.matches ? "dark" : "light") : mode;
        for (const button of buttons) {
            const selected = button.dataset.bsThemeValue === mode;
            button.setAttribute("aria-pressed", String(selected));
            button.lastElementChild.classList.toggle("d-none", !selected);
            if (selected && icon) icon.className = button.firstElementChild.className;
        }
    }

    try {
        const stored = localStorage.getItem(key);
        if (choices.includes(stored)) mode = stored;
    } catch {
        // The current page can still change its appearance without storage.
    }
    apply();
    system.addEventListener("change", apply);
    for (const button of buttons) {
        button.addEventListener("click", () => {
            mode = button.dataset.bsThemeValue;
            apply();
            try {
                localStorage.setItem(key, mode);
            } catch {
                // Storage can be unavailable in private contexts.
            }
        });
    }
})();
