"""Add forms with fields that make a second object: a tunnel's ends are made with the tunnel, in one save, and read back through the API.
A failing end, or a user without the right to add tunnel terminations, saves nothing.

Usage: add_fields_web.py BINARY (run by the test runner)"""
import re
import sys
import web
from web import same, yes

with web.Site(sys.argv[1]) as s:
    site = s.add("/api/dcim/sites/", {"name": "Rome", "slug": "rome"})
    maker = s.add("/api/dcim/manufacturers/", {"name": "Acme", "slug": "acme"})
    role = s.add("/api/dcim/device-roles/", {"name": "Core", "slug": "core"})
    kind = s.add("/api/dcim/device-types/", {"model": "SW", "slug": "sw", "manufacturer": maker, "u_height": 1})
    device = s.add("/api/dcim/devices/", {"name": "sw-1", "device_type": kind, "role": role, "site": site})
    # An interface takes one tunnel end only, so each tunnel has its own.
    ifaces = [s.add("/api/dcim/interfaces/", {"device": device, "name": f"eth{n}", "type": "1000base-t"}) for n in range(3)]
    yes('name="termination1_termination"' in s.page("/vpn/tunnels/add/")[1], "the tunnel form offers the ends")

    ends = {"name": "Ends tunnel", "status": "active", "encapsulation": "gre", "termination1_role": "peer",
            "termination1_parent": str(device), "termination1_termination": str(ifaces[0])}
    same(s.post("/vpn/tunnels/add/", ends)[0], 303, "a tunnel with one end is saved")
    tunnel = s.api("GET", "/api/vpn/tunnels/?name=Ends%20tunnel")[1]["results"]
    same(len(tunnel), 1, "the tunnel is there")
    ends_api = s.api("GET", f"/api/vpn/tunnel-terminations/?tunnel_id={tunnel[0]['id']}")[1]["results"]
    same([(t["role"]["value"], t["termination_id"]) for t in ends_api], [("peer", ifaces[0])], "the end reads back through the API")

    same(s.post("/vpn/tunnels/add/", dict(ends, name="Bad end", termination1_termination=""))[0], 400, "a role without an interface is refused")
    same(s.api("GET", "/api/vpn/tunnels/?name=Bad%20end")[1]["count"], 0, "nothing is saved for a refused end")

    # A user who may add tunnels but not their terminations: the tunnel is not saved either.
    view = ["vpn.tunnel", "vpn.tunneltermination", "dcim.interface", "dcim.device"]
    ada = s.user("ada", [("view", view), ("add", ["vpn.tunnel"])])
    same(ada.post("/vpn/tunnels/add/", dict(ends, name="Ada tunnel", termination1_termination=str(ifaces[1])))[0] in (400, 403), True, "a user without the right to add ends is refused")
    same(s.api("GET", "/api/vpn/tunnels/?name=Ada%20tunnel")[1]["count"], 0, "no tunnel is saved for that user")

    # With that right too, the same user saves the tunnel and its end.
    bob = s.user("bob", [("view", view), ("add", ["vpn.tunnel", "vpn.tunneltermination"])])
    same(bob.post("/vpn/tunnels/add/", dict(ends, name="Bob tunnel", termination1_termination=str(ifaces[2])))[0], 303, "a user with both rights saves the tunnel")
    made = s.api("GET", "/api/vpn/tunnels/?name=Bob%20tunnel")[1]["results"]
    same(len(made), 1, "the tunnel of that user is there")
    same([t["termination_id"] for t in s.api("GET", f"/api/vpn/tunnel-terminations/?tunnel_id={made[0]['id']}")[1]["results"]], [ifaces[2]], "its end reads back")
    # An FHRP group with an address: the address is made with the group, assigned to it, in the same save.
    grp = {"name": "HA", "protocol": "vrrp2", "group_id": "10", "ip_address": "10.0.0.1/24", "ip_status": "active"}
    same(s.post("/ipam/fhrp-groups/add/", grp)[0], 303, "a group with an address is saved")
    fhrp = s.api("GET", "/api/ipam/fhrp-groups/?name=HA")[1]["results"]
    same(len(fhrp), 1, "the group is there")
    addr = s.api("GET", "/api/ipam/ip-addresses/?address=10.0.0.1/24")[1]["results"]
    same([(a["role"]["value"], a["assigned_object_id"], a["assigned_object_type"]) for a in addr], [("vrrp", fhrp[0]["id"], "ipam.fhrpgroup")], "the address reads back, assigned to the group")
    same(s.post("/ipam/fhrp-groups/add/", dict(grp, name="Bad HA", ip_address="not-an-address"))[0], 400, "an address that is not one is refused")
    same(s.api("GET", "/api/ipam/fhrp-groups/?name=Bad%20HA")[1]["count"], 0, "nothing is saved for a refused address")
    cy = s.user("cy", [("view", view + ["ipam.fhrpgroup", "ipam.ipaddress", "ipam.vrf"]), ("add", ["ipam.fhrpgroup"])])
    same(cy.post("/ipam/fhrp-groups/add/", dict(grp, name="Cy HA", ip_address="10.0.1.1/24"))[0] in (400, 403), True, "a user without the right to add addresses is refused")
    same(s.api("GET", "/api/ipam/fhrp-groups/?name=Cy%20HA")[1]["count"], 0, "no group is saved for that user")

    # An address on an interface: primary for its device, then taken off again by editing it.
    ip = {"address": "10.9.0.5/24", "status": "active", "assigned_object_type": "dcim.interface", "assigned_object_id": str(ifaces[0])}
    same(s.post("/ipam/ip-addresses/add/", dict(ip, primary_for_parent="on"))[0], 303, "an address that is primary for its device is saved")
    made_ip = s.api("GET", "/api/ipam/ip-addresses/?address=10.9.0.5/24")[1]["results"]
    same(len(made_ip), 1, "the address is there")
    primary = lambda: (s.api("GET", f"/api/dcim/devices/{device}/")[1].get("primary_ip4") or {}).get("id")
    same(primary(), made_ip[0]["id"], "the device's primary address reads back")
    same(s.post(f"/ipam/ip-addresses/{made_ip[0]['id']}/edit/", dict(ip))[0], 303, "an edit without the tick saves")
    same(primary(), None, "the device has no primary address once the tick is off")
    dee = s.user("dee", [("view", view + ["ipam.ipaddress"]), ("add", ["ipam.ipaddress"])])
    same(dee.post("/ipam/ip-addresses/add/", dict(ip, address="10.9.0.6/24", primary_for_parent="on"))[0] in (400, 403), True, "a user without the right to change the device is refused")
    same(s.api("GET", "/api/ipam/ip-addresses/?address=10.9.0.6/24")[1]["count"], 0, "no address is saved for that user")

    # Plain columns: an event rule's comments, a tag's owner, a device context's primary address.
    hook = s.add("/api/extras/webhooks/", {"name": "Hook", "payload_url": "https://example.com/hook"})
    rule = s.add("/api/extras/event-rules/", {"name": "Watch", "object_types": ["dcim.site"], "event_types": ["object_created"], "action_type": "webhook", "action_object_type": "extras.webhook", "action_object_id": hook})
    same(s.post(f"/extras/event-rules/{rule}/edit/", {"name": "Watch", "comments": "Ask Ada first"})[0], 303, "an event rule's comments are saved")
    yes("Ask Ada first" in s.page(f"/extras/event-rules/{rule}/edit/")[1], "the comments read back on the edit page (the API leaves them out)")
    team = s.add("/api/users/owners/", {"name": "Team", "group": s.add("/api/users/owner-groups/", {"name": "Ops"})})
    tag = s.add("/api/extras/tags/", {"name": "Gold", "slug": "gold"})
    same(s.post(f"/extras/tags/{tag}/edit/", {"name": "Gold", "slug": "gold", "owner": str(team)})[0], 303, "a tag gets an owner")
    yes(f'name="owner" value="{team}"' in s.page(f"/extras/tags/{tag}/edit/")[1], "the owner reads back on the edit page (the API leaves it out)")
    loose = s.add("/api/ipam/ip-addresses/", {"address": "10.9.0.9/24", "status": "active"})  # on no interface of the device
    ctx = s.post("/dcim/virtual-device-contexts/add/", {"name": "Ctx", "identifier": "1", "status": "active", "device": str(device), "primary_ip4": str(loose)})[0]
    same(ctx, 400, "a device context's primary address must be on its own interfaces")
    same(s.post("/dcim/virtual-device-contexts/add/", {"name": "Ctx", "identifier": "1", "status": "active", "device": str(device)})[0], 303, "a device context without one is saved")
    same(s.api("GET", "/api/dcim/virtual-device-contexts/?name=Ctx")[1]["count"], 1, "and is there")
    yes('name="auto_sync_enabled"' in s.page("/extras/config-contexts/add/")[1], "the config context form offers auto sync")
    # A virtual chassis made with its members: they count up from the initial position, and a device already in one is refused.
    d2 = s.add("/api/dcim/devices/", {"name": "sw-2", "device_type": kind, "role": role, "site": site})
    d3 = s.add("/api/dcim/devices/", {"name": "sw-3", "device_type": kind, "role": role, "site": site})
    def member(d):
        v = s.api("GET", f"/api/dcim/devices/{d}/")[1]
        return (v.get("vc_position"), (v.get("virtual_chassis") or {}).get("id"))
    same(s.post("/dcim/virtual-chassis/add/", {"name": "Stack", "members": [str(device), str(d2)], "initial_position": "5"})[0], 303, "a virtual chassis with members is saved")
    stack = s.api("GET", "/api/dcim/virtual-chassis/?name=Stack")[1]["results"]
    same(len(stack), 1, "the chassis is there")
    same([member(device), member(d2)], [(5, stack[0]["id"]), (6, stack[0]["id"])], "the members read back with their positions")
    same(s.post("/dcim/virtual-chassis/add/", {"name": "Second", "members": [str(d3), str(device)], "initial_position": "1"})[0], 400, "a device already in a chassis is refused")
    same(s.api("GET", "/api/dcim/virtual-chassis/?name=Second")[1]["count"], 0, "nothing is saved for a refused member")
    same(member(d3), (None, None), "the other device is not made a member either")
    ops = s.user("ops", [("view", view + ["dcim.virtualchassis"]), ("add", ["dcim.virtualchassis"])])
    same(ops.post("/dcim/virtual-chassis/add/", {"name": "Ops stack", "members": [str(d3)], "initial_position": "1"})[0] in (400, 403), True, "a user without the right to change devices is refused")
    same(s.api("GET", "/api/dcim/virtual-chassis/?name=Ops%20stack")[1]["count"], 0, "no chassis is saved for that user")

    # A service made from a template: name, ports and description come from it when left empty.
    tpl = s.add("/api/ipam/service-templates/", {"name": "Web", "protocol": "tcp", "ports": [80, 443], "description": "Web front end"})
    yes(tpl, "the template is made")
    same(s.post("/ipam/services/add/", {"parent_object_type": "dcim.device", "parent_object_id": str(device), "service_template": str(tpl)})[0], 303, "a service from a template is saved")
    made_svc = s.api("GET", "/api/ipam/services/?name=Web")[1]["results"]
    same([(x["name"], x["ports"], x["description"]) for x in made_svc], [("Web", [80, 443], "Web front end")], "the service reads back with the template's values")
    same(s.post("/ipam/services/add/", {"parent_object_type": "dcim.device", "parent_object_id": str(device), "description": "No template"})[0], 400, "a service with neither name nor template is refused")
    same(s.api("GET", f"/api/ipam/services/?device_id={device}")[1]["count"], 1, "nothing is saved for that service")

    # Group members: replaced by the administrator; a user who is no administrator cannot put anyone, herself included, into a group.
    grp_ops = s.add("/api/users/groups/", {"name": "Ops group"})
    ada_id = s.api("GET", "/api/users/users/?username=ada")[1]["results"][0]["id"]
    same(s.post(f"/users/groups/{grp_ops}/edit/", {"name": "Ops group", "users": [str(ada_id)]})[0], 303, "a group gets its users")
    same(s.api("GET", f"/api/users/groups/{grp_ops}/")[1]["user_count"], 1, "the group has the user read back")
    ivy = s.user("ivy", [("view", view + ["users.group", "users.user"]), ("change", ["users.group", "users.user"])])
    ivy_id = s.api("GET", "/api/users/users/?username=ivy")[1]["results"][0]["id"]
    same(ivy.post(f"/users/groups/{grp_ops}/edit/", {"name": "Ops group", "users": [str(ada_id), str(ivy_id)]})[0] in (400, 403), True, "a user who is no administrator cannot add herself to a group")
    same(s.api("GET", f"/api/users/groups/{grp_ops}/")[1]["user_count"], 1, "the group is unchanged after the refusal")
    # Tunnel ends on a virtual machine: the type picks the parent and the interface; an interface of the other type is refused.
    ctype = s.add("/api/virtualization/cluster-types/", {"name": "Lab", "slug": "lab"})
    cluster = s.add("/api/virtualization/clusters/", {"name": "Lab cluster", "type": ctype})
    vm = s.add("/api/virtualization/virtual-machines/", {"name": "vm-1", "cluster": cluster})
    vmif = s.add("/api/virtualization/interfaces/", {"virtual_machine": vm, "name": "eth0"})
    vm_ends = {"name": "VM tunnel", "status": "active", "encapsulation": "gre", "termination1_role": "peer", "termination1_type": "virtualization.virtualmachine",
               "termination1_parent": str(vm), "termination1_termination": str(vmif), "termination2_role": "spoke", "termination2_type": "dcim.device",
               "termination2_parent": str(device), "termination2_termination": str(ifaces[1])}
    yes('name="termination1_type"' in s.page("/vpn/tunnels/add/")[1], "the tunnel form offers the end type")
    same(s.post("/vpn/tunnels/add/", dict(vm_ends, termination1_type="dcim.device"))[0], 400, "a device end with a virtual machine's interface is refused")
    same(s.api("GET", "/api/vpn/tunnels/?name=VM%20tunnel")[1]["count"], 0, "nothing is saved for that end")
    same(s.post("/vpn/tunnels/add/", vm_ends)[0], 303, "a tunnel with a device end and a virtual machine end is saved")
    vm_tunnel = s.api("GET", "/api/vpn/tunnels/?name=VM%20tunnel")[1]["results"]
    same(len(vm_tunnel), 1, "the VM tunnel is there")
    same(sorted((t["termination_type"], t["termination_id"]) for t in s.api("GET", f"/api/vpn/tunnel-terminations/?tunnel_id={vm_tunnel[0]['id']}")[1]["results"]), sorted([("virtualization.vminterface", vmif), ("dcim.interface", ifaces[1])]), "both ends read back with their types")
    eve = s.user("eve", [("view", view + ["virtualization.virtualmachine"]), ("add", ["vpn.tunnel", "vpn.tunneltermination"])])
    same(eve.post("/vpn/tunnels/add/", dict(vm_ends, name="Eve tunnel"))[0] in (400, 403), True, "a user who may not view virtual machine interfaces is refused")
    same(s.api("GET", "/api/vpn/tunnels/?name=Eve%20tunnel")[1]["count"], 0, "no tunnel is saved for that user")
    # A tunnel end added on its own: the type picks the parent, the parent the interface.
    bare = s.add("/api/vpn/tunnels/", {"name": "Bare", "status": "active", "encapsulation": "gre"})
    vmif2 = s.add("/api/virtualization/interfaces/", {"virtual_machine": vm, "name": "eth1"})
    free = s.add("/api/dcim/interfaces/", {"device": device, "name": "eth9", "type": "1000base-t"})
    end_form = {"tunnel": str(bare), "role": "peer", "end_type": "virtualization.virtualmachine", "end_parent": str(vm), "termination_id": str(vmif2)}
    same(s.post("/vpn/tunnel-terminations/add/", dict(end_form, termination_id=str(free)))[0], 400, "an interface of the other type is refused")
    same(s.api("GET", f"/api/vpn/tunnel-terminations/?tunnel_id={bare}")[1]["count"], 0, "nothing is saved for that end")
    same(s.post("/vpn/tunnel-terminations/add/", end_form)[0], 303, "an end on a virtual machine's interface is saved")
    same([(t["termination_type"], t["termination_id"]) for t in s.api("GET", f"/api/vpn/tunnel-terminations/?tunnel_id={bare}")[1]["results"]], [("virtualization.vminterface", vmif2)], "the end reads back")
    yes('name="end_type"' in s.page("/vpn/tunnel-terminations/add/")[1], "the end form offers the type")
web.done()
