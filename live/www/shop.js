// shop.js - shared code for every shop page. The cart lives in localStorage.
const $ = (s) => document.querySelector(s);
const money = (x) => "$" + x.toFixed(2);
const cart = () => { try { return JSON.parse(localStorage.getItem("cart")) || []; } catch { return []; } };
const saveCart = (c) => { try { localStorage.setItem("cart", JSON.stringify(c)); } catch {} };
const say = (text, bad) => { const m = $("#msg"); if (m) { m.textContent = text; m.className = bad ? "bad" : ""; } };

async function post(url, data) {
  const r = await fetch(url, { method: "POST", headers: { "Content-Type": "application/json" }, body: JSON.stringify(data) });
  const body = await r.json().catch(() => ({}));
  return { ok: r.ok, body };
}

async function catalog() { return (await fetch("/catalog.json")).json(); }

function card(p) {
  return `<div class="card"><h3><a href="/product.html?id=${p.id}">${p.name}</a></h3>
    <div class="price">${money(p.price)}</div>
    ${p.stock ? "" : '<div class="sold">Out of stock</div>'}
    <p><button onclick="addToCart(${p.id})">Add to cart</button></p></div>`;
}

async function addToCart(id) {
  const r = await post("/api/cart/add", { id });
  if (!r.ok) return say(r.body.error || "Could not add", true);
  const c = cart(), line = c.find((x) => x.id === id);
  line ? line.qty++ : c.push({ id, qty: 1 });
  saveCart(c);
  say("Added to cart.");
}

async function removeFromCart(id) {
  await post("/api/cart/remove", { id });
  saveCart(cart().filter((x) => x.id !== id));
  showCart();
}

async function showCart() {
  const all = await catalog(), c = cart();
  if (!c.length) return ($("#cart").innerHTML = "<p>Your cart is empty.</p>");
  let total = 0, rows = "";
  for (const line of c) {
    const p = all.find((x) => x.id === line.id);
    total += p.price * line.qty;
    rows += `<tr><td>${p.name}</td><td>${line.qty}</td><td>${money(p.price * line.qty)}</td>
      <td><button class="plain" onclick="removeFromCart(${p.id})">Remove</button></td></tr>`;
  }
  $("#cart").innerHTML = `<table><tr><th>Item</th><th>Qty</th><th>Price</th><th></th></tr>${rows}
    <tr><th>Total</th><td></td><th>${money(total)}</th><td></td></tr></table>
    <p><a href="/checkout.html"><button>Checkout</button></a></p>`;
}

const pages = {
  async home() { $("#list").innerHTML = (await catalog()).slice(0, 4).map(card).join(""); },
  async products() {
    const all = await catalog();
    const show = (ids) => ($("#list").innerHTML = all.filter((p) => !ids || ids.includes(p.id)).map(card).join(""));
    show();
    $("#search").onsubmit = async (e) => {
      e.preventDefault();
      show(await (await fetch("/api/search?q=" + encodeURIComponent($("#q").value))).json());
    };
  },
  async product() {
    const id = +new URLSearchParams(location.search).get("id");
    const p = (await catalog()).find((x) => x.id === id);
    $("#item").innerHTML = `<h1>${p.name}</h1><p>${p.desc}</p><p class="price">${money(p.price)}</p>
      ${p.stock ? `<p>${p.stock} in stock</p>` : '<p class="sold">Out of stock</p>'}
      <button onclick="addToCart(${p.id})">Add to cart</button>`;
  },
  cart: showCart,
  login() {
    const send = async (url) => {
      const r = await post(url, { user: $("#user").value, password: $("#pw").value });
      r.ok ? (location.href = "/checkout.html") : say(r.body.error, true);
    };
    $("#login").onsubmit = (e) => { e.preventDefault(); send("/api/login"); };
    $("#signup").onclick = () => send("/api/signup");
    $("#logout").onclick = async () => { const r = await post("/api/logout", {}); say(r.ok ? "Logged out." : r.body.error, !r.ok); };
  },
  checkout() {
    $("#checkout").onsubmit = async (e) => {
      e.preventDefault();
      const r = await post("/api/checkout", { items: cart(), address: $("#addr").value, coupon: $("#coupon").value });
      if (!r.ok) return say(r.body.error, true);
      const p = await post("/api/pay", { order: r.body.order, card: $("#card").value });
      if (!p.ok) return say(p.body.error, true);
      saveCart([]);
      say(`Paid ${money(r.body.total)}. Order ${r.body.order} is on its way.`);
    };
  },
};

pages[document.body.dataset.page]();
