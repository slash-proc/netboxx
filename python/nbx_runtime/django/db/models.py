# Stand-in for Django: Q is the runtime's; F is not available in scripts yet.
from nbx import Q  # noqa: F401


class F:
    def __init__(self, name):
        raise NotImplementedError("F() is not available in scripts yet.")
