import numpy as np
import pyqtgraph as pg
from oasis_api import OasisBoard
from PyQt6.QtCore import Qt
from PyQt6.QtWidgets import QDialog, QVBoxLayout

from ..utils.i18n import tr


class DataPlotDialog(QDialog):
    """Modal dialog that renders the acquired data using PyQtGraph."""

    def __init__(self, board: OasisBoard, parent=None):
        super().__init__(parent)
        self.board = board
        self.setWindowTitle(tr("plot.title"))
        self.setMinimumSize(900, 600)
        self.setWindowFlags(
            self.windowFlags()
            | Qt.WindowType.WindowMinimizeButtonHint
            | Qt.WindowType.WindowMaximizeButtonHint
        )
        self.setSizeGripEnabled(True)
        self.setWindowState(Qt.WindowState.WindowMaximized)

        layout = QVBoxLayout(self)
        self.plot_widget = pg.GraphicsLayoutWidget()
        self.plot_widget.setBackground("#1e1e1e")
        layout.addWidget(self.plot_widget)
        self.channel_plots = []
        self._render_data()

    def _render_data(self) -> None:
        data = self.board.OASISData
        time_values = self.board.t
        if data is None or time_values is None:
            return

        data = np.asarray(data)
        num_channels = int(data.shape[0])
        labels = self.board.get_channel_labels()
        cols = 2 if num_channels <= 8 else 4
        rows = int(np.ceil(num_channels / cols))

        for row in range(rows):
            for col in range(cols):
                channel_idx = row * cols + col
                plot = self.plot_widget.addPlot(row=row, col=col)
                if channel_idx >= num_channels:
                    plot.hideAxis("left")
                    plot.hideAxis("bottom")
                    continue
                channel_label = (
                    labels[channel_idx] if channel_idx < len(labels) else f"CH{channel_idx + 1}"
                )
                plot.setLabel("left", tr("plot.axis_y", label=channel_label))
                plot.setLabel("bottom", tr("plot.axis_x"))
                plot.setTitle(channel_label)
                plot.showGrid(x=True, y=True)
                plot.plot(time_values, data[channel_idx], pen=pg.mkPen("#4a9eff", width=1.2))
                self.channel_plots.append(plot)
