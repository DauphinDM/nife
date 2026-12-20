"use strict";

const status = document.getElementById("status");
const counter = document.getElementById("counter");
let clicks = 0;

if (status) {
  status.textContent = "Local assets loaded over nife://app/.";
}

if (counter) {
  counter.addEventListener("click", () => {
    clicks += 1;
    counter.textContent = `Clicks: ${clicks}`;
  });
}
