"""server.py - dummy shop whose traffic is logged into the C live index.

Every request (real or simulated) goes through serve(), which routes it and
then calls log_event() exactly once. log_event() reads the clock and calls
li_append inside one lock, so times reach the index in order.
Standard library only:  python3 server.py [--port 8080] [--rate 100]
"""
import argparse, collections, ctypes, json, os, random, secrets, threading, time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlsplit, parse_qs

HERE = os.path.dirname(os.path.abspath(__file__))
WWW = os.path.join(HERE, "www")
NAMES = json.load(open(os.path.join(WWW, "events.json")))   # shared with the dashboard
T = {name: i for i, name in enumerate(NAMES)}
CATALOG = {p["id"]: p for p in json.load(open(os.path.join(WWW, "catalog.json")))}
PAGES = {"/": "index.html", "/index.html": "index.html", "/products.html": "products.html",
         "/product.html": "product.html", "/cart.html": "cart.html",
         "/login.html": "login.html", "/checkout.html": "checkout.html"}
OUTAGE_PATHS = {"/products.html", "/product.html", "/api/cart/add", "/checkout.html", "/api/checkout", "/api/pay"}
PAGE_TYPE = {"index.html": "HOME_VIEW", "products.html": "PRODUCT_LIST", "product.html": "PRODUCT_VIEW",
             "cart.html": "CART_VIEW", "login.html": "LOGIN_PAGE", "checkout.html": "CHECKOUT_VIEW"}
CTYPES = {".html": "text/html; charset=utf-8", ".css": "text/css", ".js": "text/javascript",
          ".json": "application/json"}
MAX_BODY = 64 * 1024

lib = ctypes.CDLL(os.path.join(HERE, "liveindex.so"))
lib.li_append.argtypes = [ctypes.c_uint64, ctypes.c_int]
lib.li_count.argtypes = lib.li_count_brute.argtypes = [ctypes.c_int, ctypes.c_int, ctypes.c_uint64, ctypes.c_uint64]
lib.li_count.restype = lib.li_count_brute.restype = lib.li_size.restype = ctypes.c_uint64
lib.li_last_rebuild_ms.restype = ctypes.c_double
lib.li_preload.argtypes = [ctypes.c_uint64, ctypes.c_uint64, ctypes.c_uint64]
lib.li_count_ns.argtypes = lib.li_count_brute_ns.argtypes = [ctypes.c_int, ctypes.c_int, ctypes.c_uint64,
                                                             ctypes.c_uint64, ctypes.POINTER(ctypes.c_uint64)]
lib.li_count_ns.restype = lib.li_count_brute_ns.restype = ctypes.c_uint64
lib.li_init()

# --- logging: the only place records enter the index ---------------------
li_lock = threading.Lock()          # guards every C call and the log file
START_NS = time.monotonic_ns()     # reset after the history is preloaded
PRELOADED = 0
OFFSET = 0                          # live time 0 = end of the preloaded history (ms)
os.makedirs(os.path.join(HERE, "logs"), exist_ok=True)
access_log = open(os.path.join(HERE, "logs", "access.log"), "a", buffering=1)
stats = {"last_t": 0, "clamped": 0, "rejected": 0}
feed = collections.deque(maxlen=30)  # last 30 events, for the dashboard


def now_ms():
    return OFFSET + (time.monotonic_ns() - START_NS) // 1_000_000


def log_event(etype, status, method, path, who):
    with li_lock:
        t = now_ms()
        if not 0 <= etype < 32:
            stats["rejected"] += 1
            return
        if t < stats["last_t"]:
            stats["clamped"] += 1          # C would move it up to last_t
        stats["last_t"] = max(t, stats["last_t"])
        lib.li_append(t, etype)
        access_log.write(f"{t} {etype} {NAMES[etype]} {status} {method} {path} {who}\n")
        feed.append({"t": t, "type": etype, "status": status, "method": method, "path": path, "who": who})


# --- shop state ----------------------------------------------------------
shop_lock = threading.Lock()
users = {"demo": "demo"}
sessions = {}                       # sid -> username
orders = {}                         # order id -> (username, total)
login_fails = {}                    # username -> [times of recent failures]


def reply(status, etype, body=b"", ctype="application/json", cookie=None):
    if isinstance(body, (dict, list)):
        body = json.dumps(body).encode()
    return status, T[etype], body, ctype, cookie


def api(path, q, data, sid):
    user = sessions.get(sid)
    if path == "/api/search":
        words = q.get("q", [""])[0].lower()
        return reply(200, "SEARCH", [p["id"] for p in CATALOG.values() if words in p["name"].lower()])
    if path in ("/api/cart/add", "/api/cart/remove"):
        p = CATALOG.get(data.get("id"))
        if not p:
            return reply(404, "NOT_FOUND_404", {"error": "no such product"})
        if path.endswith("remove"):
            return reply(200, "REMOVE_FROM_CART", {"ok": True})
        if p["stock"] == 0:
            return reply(409, "OUT_OF_STOCK", {"error": p["name"] + " is out of stock"})
        return reply(200, "ADD_TO_CART", {"ok": True})
    if path == "/api/login":
        name, pw = str(data.get("user", "")), str(data.get("password", ""))
        now = time.monotonic()
        recent = [x for x in login_fails.get(name, []) if now - x < 60]
        login_fails[name] = recent
        if len(recent) >= 5:
            return reply(429, "RATE_LIMITED_429", {"error": "too many attempts, wait a minute"})
        if users.get(name) != pw:
            recent.append(now)
            return reply(401, "LOGIN_FAIL", {"error": "wrong user or password"})
        new = secrets.token_hex(8)
        sessions[new] = name
        return reply(200, "LOGIN_OK", {"user": name}, cookie=new)
    if path == "/api/signup":
        name, pw = str(data.get("user", "")), str(data.get("password", ""))
        if not name or name in users or len(pw) < 4:
            return reply(400, "SIGNUP_FAIL", {"error": "name taken or password under 4 characters"})
        users[name] = pw
        new = secrets.token_hex(8)
        sessions[new] = name
        return reply(200, "SIGNUP", {"user": name}, cookie=new)
    if path == "/api/logout":
        if not user:
            return reply(401, "SESSION_EXPIRED", {"error": "not logged in"})
        del sessions[sid]
        return reply(200, "LOGOUT", {"ok": True})
    if path == "/api/checkout":
        if not user:
            return reply(401, "SESSION_EXPIRED", {"error": "please log in first"})
        items = data.get("items") or []
        if not items:
            return reply(400, "CART_EMPTY", {"error": "your cart is empty"})
        total = 0
        for it in items:
            p = CATALOG.get(it.get("id"))
            if not p:
                return reply(404, "NOT_FOUND_404", {"error": "no such product"})
            if it.get("qty", 1) > p["stock"]:
                return reply(409, "OUT_OF_STOCK", {"error": p["name"] + " is out of stock"})
            total += p["price"] * it.get("qty", 1)
        if len(str(data.get("address", "")).strip()) < 5:
            return reply(400, "INVALID_ADDRESS", {"error": "enter a full address"})
        coupon = str(data.get("coupon", "")).strip().upper()
        if coupon and coupon != "SAVE10":
            return reply(400, "INVALID_COUPON", {"error": "unknown coupon"})
        total = round(total * (0.9 if coupon else 1), 2)
        order = secrets.token_hex(4)
        orders[order] = (user, total)
        return reply(200, "CHECKOUT_OK", {"order": order, "total": total})
    if path == "/api/pay":
        if data.get("order") not in orders:
            return reply(400, "BAD_REQUEST_400", {"error": "unknown order"})
        card = "".join(c for c in str(data.get("card", "")) if c.isdigit())
        if len(card) != 16 or card.startswith("4000"):
            return reply(402, "PAYMENT_DECLINED", {"error": "card declined"})
        del orders[data["order"]]
        return reply(200, "PAYMENT_OK", {"ok": True})
    return reply(404, "NOT_FOUND_404", {"error": "no such API"})


def route(method, path, q, body, sid):
    """Returns (status, event type, body, content type, new session id)."""
    if method not in ("GET", "POST"):
        return reply(405, "METHOD_NOT_ALLOWED_405", {"error": "use GET or POST"})
    if body is None:
        return reply(413, "PAYLOAD_TOO_LARGE_413", {"error": "body too large"})
    if path in OUTAGE_PATHS and time.monotonic() < outage_until:
        r = random.random()                # simulated database outage
        if r < 0.6:
            return reply(500, "DB_TIMEOUT_500", {"error": "database timeout"})
        if r < 0.9:
            res = route_ok(method, path, q, body, sid)
            return res[0], T["SLOW_RESPONSE"] if res[0] < 400 else res[1], *res[2:]
    return route_ok(method, path, q, body, sid)


def route_ok(method, path, q, body, sid):
    if path.startswith("/api/"):
        if method == "GET" and path != "/api/search":
            return reply(405, "METHOD_NOT_ALLOWED_405", {"error": "use POST"})
        try:
            data = json.loads(body) if body else {}
            if not isinstance(data, dict):
                raise ValueError
        except ValueError:
            return reply(400, "BAD_REQUEST_400", {"error": "body must be a JSON object"})
        with shop_lock:
            return api(path, q, data, sid)
    if method != "GET":
        return reply(405, "METHOD_NOT_ALLOWED_405", {"error": "use GET"})
    pid = q.get("id", [""])[0]
    if path == "/product.html" and not (pid.isdigit() and int(pid) in CATALOG):
        return reply(404, "NOT_FOUND_404", b"<h1>404 - no such product</h1>", "text/html")
    name = PAGES.get(path) or path.lstrip("/")
    full = os.path.realpath(os.path.join(WWW, name))
    if not full.startswith(WWW + os.sep) or not os.path.isfile(full):
        return reply(404, "NOT_FOUND_404", b"<h1>404 - page not found</h1>", "text/html")
    with open(full, "rb") as f:
        data = f.read()
    ext = os.path.splitext(full)[1]
    return reply(200, PAGE_TYPE.get(name, "STATIC_ASSET"), data, CTYPES.get(ext, "application/octet-stream"))


def serve(method, path, q, body, sid, who):
    """The one code path for real and simulated requests: route, then log once."""
    try:
        res = route(method, path, q, body, sid)
    except Exception as e:
        res = reply(500, "SERVER_ERROR_500", {"error": type(e).__name__})
    log_event(res[1], res[0], method, path, who)
    return res


# --- dashboard: never logged ---------------------------------------------
outage_until = 0.0


def admin(method, path, q):
    """Dashboard routes. Returns (status, body, content type), or None for shop routes."""
    global outage_until
    if path in ("/dashboard", "/dashboard.html", "/events.json"):
        with open(os.path.join(WWW, "events.json" if path == "/events.json" else "dashboard.html"), "rb") as f:
            return 200, f.read(), CTYPES[".json" if path == "/events.json" else ".html"]
    if path == "/api/status":
        with li_lock:
            now = now_ms()
            errors = [lib.li_count(i, i, max(0, now - 60000), now) for i in range(16, 32)]
            out = {"now": now, "offset": OFFSET, "preloaded": PRELOADED, "size": lib.li_size(),
                   "last_rebuild_ms": lib.li_last_rebuild_ms(), "errors": errors, "feed": list(feed)[::-1], **stats}
        out["outage_left"] = max(0, round(outage_until - time.monotonic()))
        return 200, out, None
    if path == "/api/outage" and method == "POST":
        outage_until = time.monotonic() + 60
        return 200, {"outage_left": 60}, None
    if path == "/api/query":
        try:
            arg = {k: int(v[0]) for k, v in q.items()}
            x, y = arg["x"], arg["y"]
        except (KeyError, ValueError):
            return 400, {"error": "need integers x, y and n or a, b"}, None
        with li_lock:
            now = now_ms()
            A, B = (max(0, now - arg["n"] * 1000), now) if "n" in arg else (arg.get("a", 0), arg.get("b", now))
            A, B = (min(max(0, v), 2**64 - 1) for v in (A, B))
            ns_index, ns_brute = ctypes.c_uint64(), ctypes.c_uint64()   # timed inside C
            got = lib.li_count_ns(x, y, A, B, ctypes.byref(ns_index))
            want = lib.li_count_brute_ns(x, y, A, B, ctypes.byref(ns_brute))
            size = lib.li_size()
        return 200, {"x": x, "y": y, "A": A, "B": B, "size": size, "index": got, "brute": want, "match": got == want,
                     "index_ns": ns_index.value, "brute_ns": ns_brute.value}, None
    return None


class Handler(BaseHTTPRequestHandler):
    def handle_any(self):
        url = urlsplit(self.path)
        n = self.headers.get("Content-Length") or "0"
        body = self.rfile.read(int(n)) if n.isdigit() and int(n) <= MAX_BODY else None
        res = admin(self.command, url.path, parse_qs(url.query))
        if res:
            status, data, ctype = res
            if ctype is None:
                data, ctype = json.dumps(data).encode(), CTYPES[".json"]
            self.send_response(status)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(data)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(data)
            return
        cookie = self.headers.get("Cookie", "")
        sid = next((c.split("=", 1)[1] for c in cookie.split("; ") if c.startswith("sid=")), None)
        status, _, data, ctype, new_sid = serve(self.command, url.path, parse_qs(url.query), body,
                                                sid, self.client_address[0])
        self.send_response(status)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(data)))
        if new_sid:
            self.send_header("Set-Cookie", f"sid={new_sid}; Path=/; HttpOnly; SameSite=Lax")
        if body is None:
            self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(data)

    do_GET = do_POST = do_PUT = do_DELETE = do_PATCH = handle_any

    def log_message(self, *args):
        pass                         # logs/access.log is the log


# --- simulated visitors: same serve() as real requests -------------------
def simulate(rate):
    rnd = random.Random(1)
    visitors = [{"sid": None, "cart": [], "user": f"visitor{i}", "order": None} for i in range(50)]
    with shop_lock:
        for v in visitors:
            users[v["user"]] = "pw" + v["user"]
    ids = list(CATALOG)
    k, start = 0, time.monotonic()
    while True:
        k += 1
        delay = start + k / rate - time.monotonic()
        if delay > 0:
            time.sleep(delay)
        v = rnd.choice(visitors)
        pid = rnd.choice(ids)
        actions = [  # (weight, method, path, query, json body)
            (12, "GET", "/", {}, None),
            (10, "GET", "/products.html", {}, None),
            (14, "GET", "/product.html", {"id": [str(pid)]}, None),
            (1, "GET", "/product.html", {"id": ["999"]}, None),
            (6, "GET", "/api/search", {"q": [rnd.choice(["lamp", "bag", "mug", "s"])]}, None),
            (8, "POST", "/api/cart/add", {}, {"id": pid}),
            (2, "POST", "/api/cart/remove", {}, {"id": pid}),
            (6, "GET", "/cart.html", {}, None),
            (10, "GET", rnd.choice(["/style.css", "/shop.js", "/catalog.json"]), {}, None),
            (1, "GET", "/old-page.html", {}, None),
        ]
        if v["sid"]:
            actions += [(4, "GET", "/checkout.html", {}, None),
                        (5, "POST", "/api/checkout", {}, {"items": [{"id": i, "qty": 1} for i in v["cart"]],
                         "address": rnd.choice(["12 Main St, Springfield"] * 9 + [""]),
                         "coupon": rnd.choice([""] * 8 + ["SAVE10", "FREE"])}),
                        (2, "POST", "/api/logout", {}, {})]
            if v["order"]:
                actions.append((8, "POST", "/api/pay", {}, {"order": v["order"],
                                "card": rnd.choice(["4242 4242 4242 4242"] * 9 + ["4000 0000 0000 0002"])}))
        else:
            actions += [(3, "GET", "/login.html", {}, None),
                        (4, "POST", "/api/login", {}, {"user": v["user"],
                         "password": "pw" + v["user"] if rnd.random() < 0.85 else "wrong"}),
                        (0.3, "POST", "/api/signup", {}, {"user": f"new{rnd.randrange(10**6)}", "password": "pw12"}),
                        (0.5, "POST", "/api/checkout", {}, {"items": []})]
        _, method, path, q, data = rnd.choices(actions, weights=[a[0] for a in actions])[0]
        body = json.dumps(data).encode() if data is not None else b""
        status, etype, out, _, new_sid = serve(method, path, q, body, v["sid"], "sim")
        if new_sid:
            v["sid"] = new_sid
        if NAMES[etype] == "ADD_TO_CART":
            v["cart"].append(pid)
        elif NAMES[etype] == "LOGOUT":
            v["sid"] = None
        elif NAMES[etype] == "CHECKOUT_OK":
            v["order"], v["cart"] = json.loads(out)["order"], []
        elif NAMES[etype] in ("PAYMENT_OK", "PAYMENT_DECLINED"):
            v["order"] = None


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=8080)
    ap.add_argument("--rate", type=float, default=100, help="simulated events per second (0 = off)")
    ap.add_argument("--preload", type=int, default=2_000_000, help="past records to preload (0 = none)")
    ap.add_argument("--history-days", type=float, default=7, help="time span of the preloaded records")
    args = ap.parse_args()
    if args.preload > 0:
        t0 = time.perf_counter()
        span = int(args.history_days * 86_400_000)
        lib.li_preload(args.preload, span, 1)
        PRELOADED, OFFSET, START_NS = args.preload, span, time.monotonic_ns()
        stats["last_t"] = OFFSET
        print(f"preloaded {args.preload:,} records over {args.history_days:g} days in "
              f"{time.perf_counter() - t0:.2f} s (index rebuild {lib.li_last_rebuild_ms():.1f} ms)", flush=True)
    if args.rate > 0:
        threading.Thread(target=simulate, args=(args.rate,), daemon=True).start()
    srv = ThreadingHTTPServer(("127.0.0.1", args.port), Handler)
    srv.daemon_threads = True
    print(f"shop on http://localhost:{args.port}  ({args.rate:g} simulated events/s)", flush=True)
    srv.serve_forever()
