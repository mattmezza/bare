(() => {
    const form = document.getElementById("file-upload");
    if (!form) return;
    const button = form.querySelector("button");
    const status = form.querySelector("output");
    const messages = {
        403: "Your session cannot upload this file. Reload the page and try again.",
        404: "Files are unavailable in this workspace.",
        409: "That file identifier is already in use.",
        413: "Choose a file up to 8 MiB.",
        422: "Check the identifier and choose a nonempty file.",
        503: "File uploads are busy. Try again shortly.",
    };
    form.addEventListener("submit", async event => {
        event.preventDefault();
        if (button.disabled) return;
        const file = form.elements.upload.files[0];
        if (!file?.size || file.size > Number(form.dataset.limit)) {
            status.textContent = "Choose a nonempty file up to 8 MiB.";
            return;
        }
        button.disabled = true;
        status.textContent = "Uploading…";
        try {
            const id = encodeURIComponent(form.elements.file_id.value);
            const response = await fetch(form.action + "/" + id, {
                method: "PUT",
                credentials: "same-origin",
                redirect: "manual",
                headers: {
                    "Content-Type": "application/octet-stream",
                    "X-CSRF-Token": form.elements.csrf.value,
                },
                body: file,
            });
            if (response.type === "opaqueredirect" || response.status === 401) {
                window.location.assign("/sign-in");
                return;
            } else if (response.ok) {
                window.location.assign(form.action);
                return;
            } else {
                status.textContent = messages[response.status] || "Upload failed. Try again.";
            }
        } catch {
            status.textContent = "Upload interrupted. Check your connection and try again.";
        }
        button.disabled = false;
    });
    button.disabled = false;
})();
