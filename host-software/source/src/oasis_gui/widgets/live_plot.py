"""Lightweight 8-channel scrolling waveform for TCP live preview."""

from __future__ import annotations

import numpy as np
import pyqtgraph as pg
from PyQt6.QtCore import Qt
from PyQt6.QtWidgets import QSizePolicy, QWidget

_CHANNEL_COLORS = (
    "#4a9eff", "#ff6b6b", "#5fd39a", "#ffb84a",
    "#b98cff", "#4ad4d4", "#ff8fd0", "#a8d05f",
)


class LivePlotWidget(pg.GraphicsLayoutWidget):
    """Eight stacked plots updated incrementally from live frames."""

    MAX_POINTS = 20000

    def __init__(self, parent: QWidget | None = None):
        super().__init__(parent)
        self.setBackground("#1e1e1e")
        self.setSizePolicy(QSizePolicy.Policy.Expanding, QSizePolicy.Policy.Expanding)
        self._plots: list = []
        self._curves: list = []
        self._x = np.array([], dtype=float)
        self._y = [np.array([], dtype=float) for _ in range(8)]
        # Tight vertical spacing: eight stacked plots must share a limited
        # panel height, so keep inter-plot gaps minimal.
        self.ci.layout.setSpacing(1)
        for ch in range(8):
            plot = self.addPlot(row=ch, col=0)
            plot.setLabel("left", f"CH{ch + 1}")
            if ch < 7:
                plot.hideAxis("bottom")
            else:
                plot.setLabel("bottom", "Time (s)")
            plot.showGrid(x=True, y=True, alpha=0.3)
            plot.setYRange(-1, 1)
            curve = plot.plot([], [], pen=pg.mkPen(_CHANNEL_COLORS[ch], width=1.1))
            self._plots.append(plot)
            self._curves.append(curve)

    def reset(self) -> None:
        self._x = np.array([], dtype=float)
        self._y = [np.array([], dtype=float) for _ in range(8)]
        for ch in range(8):
            self._curves[ch].setData([], [])
            self._plots[ch].setYRange(-1, 1)

    def append_frame(self, frame: dict) -> None:
        time = np.asarray(frame["time"], dtype=float)
        data = np.asarray(frame["data"], dtype=float)
        if data.shape[0] != 8 or time.shape[0] != data.shape[1]:
            return
        self._x = np.concatenate((self._x, time))
        for ch in range(8):
            self._y[ch] = np.concatenate((self._y[ch], data[ch]))
        if self._x.size > self.MAX_POINTS:
            cut = self._x.size - self.MAX_POINTS
            self._x = self._x[cut:]
            for ch in range(8):
                self._y[ch] = self._y[ch][cut:]
        for ch in range(8):
            self._curves[ch].setData(self._x, self._y[ch])
        if self._x.size:
            for ch in range(8):
                y = self._y[ch]
                if y.size == 0:
                    continue
                lo = float(y.min())
                hi = float(y.max())
                mid = (lo + hi) / 2.0
                # Visible height must cover the full peak-to-peak span plus a
                # small margin. Using 10% of ptp here clipped ~80% of the
                # waveform and made every channel look like a flat line.
                half = max((hi - lo) * 0.6, 1e-3)
                self._plots[ch].setYRange(mid - half, mid + half, padding=0.0)
            self._plots[7].setXRange(float(self._x[0]), float(self._x[-1]), padding=0.0)
