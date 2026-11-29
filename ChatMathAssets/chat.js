'use strict';
const message = document.getElementById('message');
const reportHeight = () => {
  if (message.hasChildNodes()) {
    window.webkit.messageHandlers.chatHeight.postMessage(message.getBoundingClientRect().height);
  }
};
new ResizeObserver(reportHeight).observe(message);
let pending;
let frame;
window.renderChatMessage = (source, user) => {
  pending = { source, user };
  if (frame !== undefined) return;
  frame = requestAnimationFrame(() => {
    frame = undefined;
    const content = CodexMarkdown.render(pending.source);
    if (!content.hasChildNodes()) return;
    message.classList.toggle('user', pending.user);
    message.replaceChildren(content);
    reportHeight();
  });
};
