(function(n) {
  n.adapter(function(event) {
    if (event === "kill") return [3];
    if (event === "environment") return [1];
    return [];
  });
  // The device adapter alone decides how a paused game looks; game rules never see the phase.
  n.renderer(function(paused) {
    return (paused ? "paused " : "") + n.read(0) + ":" + n.read(1) + ":" + n.read(2);
  });
})(__mjaculusModules["tet-bayou"]);
