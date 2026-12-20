"use strict";

let greetInputEl;
let greetMsgEl;

function greet() {
  const name = greetInputEl ? greetInputEl.value : "";
  if (greetMsgEl) {
    greetMsgEl.textContent = `Hello ${name}, you have been greeted from WebFrame!`;
  }
}

window.addEventListener("DOMContentLoaded", () => {
  greetInputEl = document.querySelector("#greet-input");
  greetMsgEl = document.querySelector("#greet-msg");
  const form = document.querySelector("#greet-form");
  if (form) {
    form.addEventListener("submit", (event) => {
      event.preventDefault();
      greet();
    });
  }
  for (const link of document.querySelectorAll("a.logo-link")) {
    link.addEventListener("click", (event) => {
      event.preventDefault();
    });
  }
});
