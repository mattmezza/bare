const projectName = document.querySelector("[data-project-name]");
if (projectName) {
    const names = [projectName.textContent, "bookings", "inventory", "helpdesk", "studio"];
    const reducedMotion = window.matchMedia("(prefers-reduced-motion: reduce)");
    let index = 0;
    let timer;

    const updateRotation = () => {
        window.clearInterval(timer);
        if (reducedMotion.matches || document.hidden) return;
        timer = window.setInterval(() => {
            const selection = window.getSelection();
            if (projectName.matches(":hover") || selection?.containsNode(projectName, true)) return;
            index = (index + 1) % names.length;
            projectName.textContent = names[index];
        }, 5000);
    };

    reducedMotion.addEventListener("change", updateRotation);
    document.addEventListener("visibilitychange", updateRotation);
    updateRotation();
}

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

const sections = Array.from(document.querySelectorAll(".guide-body h2[id], .guide-body h3[id]"));
const contents = Array.from(document.querySelectorAll(".toc-panel a"));
if (sections.length && contents.length) {
    const updateContents = () => {
        let active;
        for (const section of sections) {
            if (section.getBoundingClientRect().top > 140) break;
            if (contents.some(link => link.hash === `#${section.id}`)) active = section.id;
        }
        for (const link of contents) {
            if (active && link.hash === `#${active}`) link.setAttribute("aria-current", "location");
            else link.removeAttribute("aria-current");
        }
    };
    let frame = 0;
    const scheduleContentsUpdate = () => {
        if (frame) return;
        frame = window.requestAnimationFrame(() => {
            frame = 0;
            updateContents();
        });
    };
    window.addEventListener("scroll", scheduleContentsUpdate, { passive: true });
    window.addEventListener("resize", scheduleContentsUpdate);
    scheduleContentsUpdate();
}
