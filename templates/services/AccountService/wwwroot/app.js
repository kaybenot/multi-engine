// How a website uses the account service's API. Plain JavaScript, no build step: copy what you need.
// Texts in English and Polish (the browser's language picks).
const pl = (navigator.language || "en").toLowerCase().startsWith("pl");
const T = {
  register: ["Create an account", "Załóż konto"],
  login: ["Sign in", "Zaloguj się"],
  email: ["Email", "E-mail"],
  password: ["Password", "Hasło"],
  newPassword: ["New password", "Nowe hasło"],
  name: ["Name in the game", "Nazwa w grze"],
  forgot: ["Forgot your password?", "Nie pamiętasz hasła?"],
  sendLink: ["Send me a link", "Wyślij mi link"],
  resend: ["Send the confirmation again", "Wyślij potwierdzenie ponownie"],
  save: ["Save", "Zapisz"],
  signOut: ["Sign out", "Wyloguj"],
  sent: ["Done. If the address can get mail, a message is on its way.", "Gotowe. Jeśli na ten adres da się wysłać wiadomość, właśnie wyszła."],
  confirmed: ["Your email address is confirmed. You can play.", "Adres e-mail potwierdzony. Możesz grać."],
  passwordSet: ["Your new password is set. Sign in again in the game.", "Nowe hasło ustawione. Zaloguj się ponownie w grze."],
  signedIn: ["Signed in as", "Zalogowano jako"],
  notConfirmed: ["(email not confirmed yet)", "(e-mail jeszcze niepotwierdzony)"],
  confirming: ["Confirming...", "Potwierdzanie..."],
};
const t = key => T[key][pl ? 1 : 0];
document.querySelectorAll("[data-t]").forEach(e => (e.textContent = t(e.dataset.t)));
document.querySelectorAll("[data-ph]").forEach(e => (e.placeholder = t(e.dataset.ph)));

async function api(path, body, token) {
  const headers = { "Content-Type": "application/json" };
  if (token) headers.Authorization = "Bearer " + token;
  const response = await fetch("/api" + path, { method: body === undefined ? "GET" : "POST", headers, body: body === undefined ? undefined : JSON.stringify({ ...body, lang: pl ? "pl" : "en" }) });
  const json = await response.json().catch(() => ({}));
  if (!response.ok) throw new Error(json.message || response.statusText);
  return json;
}

function show(id, text, error = false) {
  const e = document.getElementById(id);
  e.textContent = text;
  e.className = error ? "message error" : "message";
}

function form(id, handler) {
  const f = document.getElementById(id);
  if (!f) return;
  f.addEventListener("submit", async ev => {
    ev.preventDefault();
    const data = Object.fromEntries(new FormData(f));
    try { await handler(data); }
    catch (e) { show(id + "-message", e.message, true); }
  });
}

const token = new URLSearchParams(location.search).get("token");

form("register", async d => {
  await api("/register", d);
  show("register-message", t("sent"));
});

form("login", async d => {
  // A website signs in without a game: an access token for /api/me, a refresh token for later.
  const r = await api("/login", d);
  sessionStorage.setItem("access", r.accessToken);
  show("login-message", `${t("signedIn")} ${r.account.name} ${r.account.verified ? "" : t("notConfirmed")}`);
});

form("resend", async d => {
  await api("/confirm/resend", d);
  show("resend-message", t("sent"));
});

form("forgot", async d => {
  await api("/password/forgot", d);
  show("forgot-message", t("sent"));
});

form("reset", async d => {
  await api("/password/reset", { token, password: d.password });
  show("reset-message", t("passwordSet"));
});

if (document.getElementById("confirm-message")) {
  show("confirm-message", t("confirming"));
  api("/confirm", { token }).then(() => show("confirm-message", t("confirmed")), e => show("confirm-message", e.message, true));
}
