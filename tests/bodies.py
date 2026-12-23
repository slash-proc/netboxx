"""Values that a type needs beyond its required fields, so that the test can make it (applied after the writable fields).
"@key" is one object of that model, made once; "@key#name" is a second object of it, with the overrides of "key#name".
A None is sent as null. Used by required_web.py and defaults_web.py."""
OVERRIDE = {
    "circuits.circuitgroupassignment": {"member_type": "circuits.circuit", "member_id": "@circuits.circuit"},
    "dcim.cable": {"a_terminations": [{"object_type": "dcim.interface", "object_id": "@dcim.interface"}],
                   "b_terminations": [{"object_type": "dcim.interface", "object_id": "@dcim.interface#b"}]},
    "dcim.devicetype#parent": {"subdevice_role": "parent"},
    "dcim.device#parent": {"device_type": "@dcim.devicetype#parent"},
    "dcim.devicebay": {"device": "@dcim.device#parent", "installed_device": None},
    "dcim.devicebaytemplate": {"device_type": "@dcim.devicetype#parent"},
    "dcim.interface": {"type": "1000base-t"},
    "dcim.interface#b": {"type": "1000base-t"},
    "dcim.interfacetemplate": {"type": "1000base-t", "channels": None, "channel_id": None, "rf_role": None},
    "dcim.interface#virt": {"type": "virtual"},
    "circuits.virtualcircuittermination": {"interface": "@dcim.interface#virt"},
    "extras.eventrule": {"action_type": "webhook", "action_object_type": "extras.webhook", "action_object_id": "@extras.webhook"},
    "dcim.interface#wa": {"type": "ieee802.11a"},
    "dcim.interface#wb": {"type": "ieee802.11a"},
    "wireless.wirelesslink": {"interface_a": "@dcim.interface#wa", "interface_b": "@dcim.interface#wb", "ssid": "cmp"},
    "ipam.service": {"parent_object_type": "dcim.device", "parent_object_id": "@dcim.device", "protocol": "tcp", "ports": [22]},
    "ipam.servicetemplate": {"protocol": "tcp", "ports": [22]},
    "ipam.aggregate": {"prefix": "198.18.0.0/24"},
    "virtualization.virtualmachine": {"site": "@dcim.site", "device": None, "cluster": None},
}


def resolve(value, make):
    if isinstance(value, str) and value.startswith("@"):
        return make(value[1:])
    if isinstance(value, list):
        return [resolve(v, make) for v in value]
    if isinstance(value, dict):
        return {k: resolve(v, make) for k, v in value.items()}
    return value
