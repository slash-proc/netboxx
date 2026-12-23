# Stand-in for NetBox's extras.reports: a report is a class with test_ methods and no run(); its log methods take the object first.
from .scripts import Script

__all__ = ["Report"]


class Report(Script):
    def log(self, message):
        super().log_info(message)

    def log_success(self, obj=None, message=None):
        super().log_success(message, obj)

    def log_info(self, obj=None, message=None):
        super().log_info(message, obj)

    def log_warning(self, obj=None, message=None):
        super().log_warning(message, obj)

    def log_failure(self, obj=None, message=None):
        super().log_failure(message, obj)

    def log_debug(self, obj=None, message=None):
        super().log_debug(message, obj)

    def pre_run(self):
        pass

    def post_run(self):
        pass
