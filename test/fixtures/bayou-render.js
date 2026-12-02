(function(n) {
  n.adapter(function(event) {
    if (event === "kill") return [3];
    if (event === "environment") return [1];
    return [];
  });
  n.renderer(function() {
    return n.read(0) + ":" + n.read(1) + ":" + n.read(2);
  });
})(__mjaculusModules["tet-bayou"]);
