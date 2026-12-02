for (const table of document.querySelectorAll("main table")) {
    const wrapper = document.createElement("div");
    wrapper.className = "table-wrap";
    table.before(wrapper);
    wrapper.append(table);
}
if (navigator.clipboard) {
    for (const code of document.querySelectorAll("main pre")) {
        const container = code.closest(".codehilite") || document.createElement("div");
        if (!container.isConnected) {
            code.before(container);
            container.append(code);
        }
        container.classList.add("has-copy");
        const copy = document.createElement("button");
        copy.className = "copy-code";
        copy.type = "button";
        copy.textContent = "Copy";
        copy.setAttribute("aria-label", "Copy code");
        copy.addEventListener("click", async () => {
            try {
                await navigator.clipboard.writeText(code.textContent.trimEnd());
                copy.textContent = "Copied";
            } catch {
                copy.textContent = "Select code";
            }
            window.setTimeout(() => { copy.textContent = "Copy"; }, 1600);
        });
        container.append(copy);
    }
}
