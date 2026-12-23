# Stand-in for NetBox's utilities.exceptions.
class AbortScript(Exception):
    """Stops a script at once; the log keeps what was written before."""
