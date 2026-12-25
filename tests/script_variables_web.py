"""Script variables in the browser: the decimal, date, datetime, IP with mask, IP network and string variables. Each wrong value
is refused beside its field and starts no run; the right values reach the script with their Python types; the list needs
only the view right on scripts."""
import re, sqlite3, sys, time
import web
from web import same, yes, done


def upload(s, name, content):
    boundary = "NBXBOUNDARY"
    head = f'--{boundary}\r\nContent-Disposition: form-data; name="file"; filename="{name}"\r\nContent-Type: text/x-python\r\n\r\n'
    body = head.encode() + content.encode() + f"\r\n--{boundary}--\r\n".encode()
    return s.ask("POST", "/extras/scripts/add/", body=body, headers={"Content-Type": f"multipart/form-data; boundary={boundary}"})


def post(client, path, fields):
    boundary = "NBXBOUNDARY"
    body = "".join(f'--{boundary}\r\nContent-Disposition: form-data; name="{k}"\r\n\r\n{v}\r\n' for k, v in fields.items()) + f"--{boundary}--\r\n"
    return client.ask("POST", path, body=body.encode(), headers={"Content-Type": f"multipart/form-data; boundary={boundary}"})


def newest(db, sid):
    con = sqlite3.connect(db, timeout=5)
    try:
        return con.execute("SELECT max(id) FROM core_job WHERE object_id = ?", (sid,)).fetchone()[0]
    finally:
        con.close()


def job(db, job_id):
    con = sqlite3.connect(db, timeout=5)
    try:
        return con.execute("SELECT status, data FROM core_job WHERE id = ?", (job_id,)).fetchone()
    finally:
        con.close()


def wait_for(db, job_id, statuses, seconds=20):
    end = time.time() + seconds
    found = job(db, job_id)
    while time.time() < end and (found is None or found[0] not in statuses):
        time.sleep(0.2)
        found = job(db, job_id)
    return found

VARS = '''from extras.scripts import Script, DecimalVar, DateVar, DateTimeVar, IPAddressWithMaskVar, IPNetworkVar, StringVar


class Vars(Script):
    class Meta:
        name = "Vars"

    price = DecimalVar(min_value=0, max_value=10, max_digits=4, decimal_places=2)
    day = DateVar()
    when = DateTimeVar(required=False)
    addr = IPAddressWithMaskVar(required=False)
    net = IPNetworkVar(min_prefix_length=16, max_prefix_length=24, required=False)
    code = StringVar(min_length=2, regex="^[A-Z]+$", required=False)

    def run(self, data, commit):
        self.log_info(f"{type(data['price']).__name__} {data['price']}")
        self.log_info(f"{type(data['day']).__name__} {data['day']}")
        self.log_info(f"{type(data['when']).__name__} {data['when']}")
        return "done"
'''

RIGHT = {"var_price": "1.50", "var_day": "2026-12-23", "var_when": "2026-12-23T10:30", "var_addr": "10.0.0.1/24",
         "var_net": "10.0.0.0/24", "var_code": "AB"}

# each wrong value with the message it must show
WRONG = [
    ("var_price", "2.345", "no more than 2 decimal places"),
    ("var_price", "11", "less than or equal to 10"),
    ("var_price", "1e-3", "no more than 2 decimal places"),
    ("var_price", "123.4", "no more than 2 digits before the decimal point"),
    ("var_price", "abc", "Enter a number."),
    ("var_day", "2026-02-30", "Enter a valid date"),
    ("var_when", "2026-12-23T25:00", "Enter a valid date and time."),
    ("var_addr", "10.0.0.1", "Enter a valid address with a mask"),
    ("var_net", "10.0.0.1/24", "host bits must be zero"),
    ("var_net", "10.0.0.0/12", "at least 16"),
    ("var_code", "a", "at least 2 characters"),
    ("var_code", "ab1", "matches the pattern"),
]

PAGE = "/extras/scripts/vars.Vars/"

with web.Site(sys.argv[1], conf="scripts = on\n") as s:
    status, _ = upload(s, "vars.py", VARS)
    same(status, 303, "the upload of vars.py redirects")
    sid = s.api("GET", "/api/extras/scripts/vars.Vars/")[1]["id"]

    status, text = s.ask("GET", PAGE)
    same(status, 200, "the form answers")
    yes('type="date"' in text and 'type="datetime-local"' in text, "the date and the datetime have their widgets")

    status, text = post(s, PAGE, {"var_day": "2026-12-23", "var_code": "AB"})
    same(status, 200, "a missing required decimal answers with the form")
    yes("This field is required." in text, "the missing decimal is shown beside it")

    for name, value, message in WRONG:
        before = newest(s.db, sid)
        status, text = post(s, PAGE, {**RIGHT, name: value})
        same(status, 200, f"{name} = {value!r} is refused with the form")
        yes(message in text, f"{name} = {value!r} shows: {message}")
        same(newest(s.db, sid), before, f"{name} = {value!r} starts no run")

    # through the API a number is what Python's str() makes of it, here 1e-06: a decimal like any other
    data = {k.removeprefix("var_"): v for k, v in RIGHT.items()}
    status, body = s.api("POST", f"/api/extras/scripts/{sid}/", {"data": {**data, "price": 0.000001}, "commit": False})
    same((status, body.get("data")), (400, {"price": ["Ensure that there are no more than 4 digits in total."]}), "a small number is a number")

    status, text = post(s, PAGE, {**RIGHT, "var_price": "1.50", "commit": "1"})
    same(status, 303, "the right values start a run " + str(re.findall(r'notice error">([^<]*)', text)))
    ran = newest(s.db, sid)
    same(wait_for(s.db, ran, ("completed", "errored"))[0], "completed", "the run with the right values completes")
    text = s.ask("GET", f"/extras/scripts/results/{ran}/")[1]
    yes("Decimal 1.50" in text, "the script gets a Decimal")
    yes("date 2026-12-23" in text, "the script gets a date")
    yes("datetime 2026-12-23 10:30:00" in text, "the script gets a datetime")

    viewer = s.user("viewer", [("view", ["extras.script"])])
    status, _ = viewer.ask("GET", "/extras/scripts/")
    same(status, 200, "a viewer with the view right on scripts sees the list")

done()
