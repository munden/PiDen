class PidenError(Exception):
    """A failure the player can be told about. str(e) is one readable line."""

    def __init__(self, message):
        message = " ".join(str(message).split())
        Exception.__init__(self, message)
        self.message = message


class ToolMissing(PidenError):
    """A required external program (nmcli, bluetoothctl, ...) is not installed."""
