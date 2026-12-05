// Apply the saved layout as early as the browser can load this file.
if (history.state?.softlineDocked)
  document.getElementById('chat').classList.remove('welcome-state');
