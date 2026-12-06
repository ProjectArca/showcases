const port = Number(process.env.PORT || 18082);

Bun.serve({
  port,
  async fetch(req) {
    const url = new URL(req.url);
    if (req.method === "GET" && url.pathname === "/json") {
      return Response.json({ message: "hello", ok: true });
    }
    if (req.method === "GET" && url.pathname.startsWith("/users/")) {
      const id = url.pathname.slice(7);
      return Response.json({ id, role: "member" });
    }
    if (req.method === "POST" && url.pathname === "/echo") {
      const body = await req.text();
      return new Response(body, {
        status: 200,
        headers: { "Content-Type": "application/json" },
      });
    }
    return new Response("Not Found", { status: 404 });
  },
});
console.log("READY");
