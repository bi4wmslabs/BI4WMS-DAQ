import threading

from oasis_api import OasisBoard
from PyQt6.QtCore import QThread, pyqtSignal

from .multiboard import collect_serial_sources_parallel, merge_primary_with_additional
from .i18n import tr

_PRIMARY_KEY = "__primary__"


class AcquisitionThread(QThread):
    """Worker thread that acquires data from the OasisBoard.

    When ``additional_ports`` are given, the boards on those ports sample in
    sync with the primary board (shared CONVST line). After the primary
    acquisition their capture files are pulled via USB MSC and merged into the
    primary board's data.
    """

    progress = pyqtSignal(int)
    log = pyqtSignal(str)
    finished = pyqtSignal(object)

    def __init__(
        self,
        board: OasisBoard,
        custom_filename=None,
        additional_ports=None,
        primary_label="primary",
    ):
        super().__init__()
        self.board = board
        self.custom_filename = custom_filename
        self.additional_ports = list(additional_ports or [])
        self.primary_label = primary_label

    def _make_overall_progress(self):
        """Aggregate per-board progress into a single 0-100 percentage."""
        state = {key: 0 for key in [_PRIMARY_KEY] + self.additional_ports}
        lock = threading.Lock()
        last_overall = [-1]

        def update(key, percent):
            with lock:
                percent = int(max(0, min(100, percent)))
                if percent <= state.get(key, 0):
                    return
                state[key] = percent
                overall = int(round(sum(state.values()) / len(state)))
                if overall != last_overall[0]:
                    last_overall[0] = overall
                    self.progress.emit(overall)

        return update

    def run(self) -> None:
        overall = self._make_overall_progress() if self.additional_ports else None
        try:
            self.board.acquire(
                print_log=self.log.emit,
                progress=(
                    self.progress.emit
                    if overall is None
                    else lambda percent: overall(_PRIMARY_KEY, percent)
                ),
                custom_filename=self.custom_filename,
            )
        except Exception as exc:  # pragma: no cover - safety log
            self.log.emit(f"[{tr('tag.error')}] {exc}")
            self.finished.emit(None)
            return

        if self.additional_ports:
            try:
                overall(_PRIMARY_KEY, 100)
                self.log.emit(
                    f"[{tr('tag.gui')}] "
                    + tr("log.pulling", count=len(self.additional_ports))
                )
                sources = collect_serial_sources_parallel(
                    filename=self.custom_filename,
                    serial_ports=self.additional_ports,
                    t_sample=self.board.t_sample,
                    f_sample=self.board.f_sample,
                    download_progress=overall,
                )
                merged = merge_primary_with_additional(
                    self.board,
                    sources,
                    align="truncate",
                    primary_label=self.primary_label,
                )
                self.log.emit(
                    f"[{tr('tag.gui')}] "
                    + tr(
                        "log.merged",
                        boards=merged["board_count"],
                        channels=merged["total_channels"],
                        samples=merged["samples"],
                    )
                )
            except Exception as exc:
                self.log.emit(f"[{tr('tag.error')}] " + tr("log.merge_failed", exc=exc))
                self.log.emit(f"[{tr('tag.gui')}] " + tr("log.primary_only"))

        self.finished.emit(self.board)


class BoardCommandThread(QThread):
    """Worker thread that runs a single OasisBoard call off the GUI thread."""

    result = pyqtSignal(object)
    failed = pyqtSignal(object)

    def __init__(self, fn, args=(), kwargs=None):
        super().__init__()
        self._fn = fn
        self._args = args
        self._kwargs = kwargs or {}

    def run(self) -> None:
        try:
            value = self._fn(*self._args, **self._kwargs)
            self.result.emit(value)
        except Exception as exc:
            self.failed.emit(exc)
