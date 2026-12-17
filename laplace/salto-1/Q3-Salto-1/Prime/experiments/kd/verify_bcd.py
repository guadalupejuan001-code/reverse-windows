"""Compare the object/value trees exported by hivex, independently of the emulator."""
import base64
import json
import subprocess
import sys
import xml.etree.ElementTree as ET


def load(path):
    root = ET.fromstring(subprocess.check_output(["hivexml", path]))
    values = {}

    def visit(node, parent):
        path = (*parent, node.attrib["name"].lower())
        for val in node.findall("value"):
            values[(*path, val.attrib["key"].lower())] = (val.get("type"), val.get("value"))
        for child in node.findall("node"):
            visit(child, path)

    visit(root.find("node"), ())
    return values


before, after = (load(name) for name in sys.argv[1:])
boot = ("system", "objects", "{9dea862c-5cdd-4e70-acc1-f32b344d4795}", "elements")
loader_id = before[(*boot, "23000003", "element")][1].lower()
loader = ("system", "objects", loader_id, "elements")
booleans = {(*loader, key, "element") for key in ("16000010", "260000a0")}
assert before[(*loader, "12000002", "element")][1].lower() == r"\windows\system32\boot\winload.efi"
assert before.items() <= after.items()
assert set(after) - set(before) == booleans
assert all(after[k] == ("binary", base64.b64encode(b"\x01").decode()) for k in booleans)
serial = ("system", "objects", "{4636856e-540f-4170-a130-a84776f4c654}", "elements")
port = [int.from_bytes(base64.b64decode(after[(*serial, k, "element")][1]),"little")
        for k in ("15000011", "15000013", "15000014")]
assert port == [0, 1, 115200]
print(json.dumps({"loader":loader_id,"original_values":len(before),"unchanged_values":len(before),
                  "added_loader_booleans":["16000010","260000a0"],"serial_port":port[1],"baud":port[2]}))
