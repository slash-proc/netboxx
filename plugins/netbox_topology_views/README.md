# Topology Views

The plugin netbox-topology-views 5.0.3 for this program: a map of devices and their cables, circuits, power feeds,
wireless links and logical connections. See NOTICE for where it comes from.

```ini
plugins = netbox_topology_views
# offers "Save positions": the place of a dragged node is kept
plugin_netbox_topology_views_allow_coordinates_saving = on
# on: kept without ticking it
plugin_netbox_topology_views_always_save_coordinates = off
```

Both settings are off unless set. The map is at `/plugins/netbox_topology_views/topology/`.

## Permissions

| To | A person needs |
|---|---|
| see the map | view on sites and devices; what else may be seen decides what is drawn |
| see saved positions | view on coordinate groups, coordinates, circuit coordinates, power panel coordinates and power feed coordinates |
| save positions | what seeing them takes, and add and change on the coordinate types; add on coordinate groups while the group "default" does not exist |
| keep individual options | change on individual options |
| give roles a picture | view on sites; view, add and change on device roles |

## Where it differs from the original

- Saved positions and coordinate groups follow the person's rights. The original shows them to everyone who sees the map and
  creates the group "default" for whoever saves first. Here a person without the right sees the map laid out afresh and is told so;
  a node can still be dragged in the current view.
- Nodes are drawn as tiles in the role's colour with the plugin's own icons. The original's pictures are on the Images page and
  can be given to a role.
- The map lays itself out and then stays still. With grouping on, devices of a group are placed together.
- Someone who has saved no options sees cables shown and names under the icons; the original shows neither until asked.
- In the draw.io file, nodes without a saved position are set out in rows with the original's hint, not on top of each other.
- The Images page names the other three kinds of node "ct<type>" (such as ctdcim.powerpanel) in its API, not by a number.
