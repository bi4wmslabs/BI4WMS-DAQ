"""Helpers for distributed multi-board sampling.

All boards share the CONVST line, so the primary board broadcasts the sample
parameters (including the filename) and every board stores the same capture on
its own SD card. After the acquisition the files are pulled from each board's
USB MSC volume and merged into the primary board's in-memory data.
"""

import tempfile
import threading
from concurrent.futures import ThreadPoolExecutor, as_completed
from datetime import datetime

import numpy as np
from oasis_api import OasisBoard

from .i18n import tr

DEFAULT_SERIAL_BAUDRATE = 1_000_000
DEFAULT_PULL_TIMEOUT_S = 30.0


def default_filename() -> str:
    return datetime.now().strftime("%Y-%m-%d-%H.%M.%S")


def collect_serial_sources_parallel(
    filename,
    serial_ports,
    t_sample,
    f_sample,
    baudrate=DEFAULT_SERIAL_BAUDRATE,
    timeout_s=DEFAULT_PULL_TIMEOUT_S,
    download_progress=None,
):
    """Pull the stored capture from each board's USB MSC volume in parallel.

    Returns one source dict per port (meta/raw/pretrigger paths and device
    name), ordered like ``serial_ports``.
    """
    ports = []
    seen = set()
    for port in serial_ports:
        if port and port not in seen:
            seen.add(port)
            ports.append(port)
    if not ports:
        return []

    output_dir = tempfile.mkdtemp(prefix=f"oasis_pull_{filename}_")
    index_map = {port: idx for idx, port in enumerate(ports)}
    progress_lock = threading.Lock()
    effective_timeout_s = max(float(timeout_s), float(t_sample) * 2.0 + 10.0)

    def on_download_progress(port, percent):
        if download_progress is None:
            return
        with progress_lock:
            download_progress(port, percent)

    def pull_one(port):
        pull_board = OasisBoard(mode="serial", port=port, baudrate=baudrate)
        result = pull_board.collect_distributed_serial_files(
            filename=filename,
            serial_ports=[port],
            t_sample=t_sample,
            f_sample=f_sample,
            output_dir=output_dir,
            baudrate=baudrate,
            timeout=effective_timeout_s,
            print_log=lambda *_: None,
            download_progress=on_download_progress,
        )
        if not result:
            raise RuntimeError(tr("err.no_file_collected"))
        return result[0]

    sources = []
    errors = []
    with ThreadPoolExecutor(max_workers=len(ports)) as pool:
        futures = {pool.submit(pull_one, port): port for port in ports}
        for future in as_completed(futures):
            port = futures[future]
            try:
                entry = future.result()
                sources.append(entry)
                on_download_progress(port, 100)
            except Exception as exc:
                errors.append(f"{port}: {exc}")

    if errors:
        raise RuntimeError(tr("err.parallel_pull", detail=" | ".join(errors)))

    sources.sort(key=lambda entry: index_map.get(entry.get("port", ""), 9999))
    return sources


def merge_primary_with_additional(
    board, additional_sources, align="truncate", primary_label="primary"
):
    """Merge additional boards' file sources into the primary board's data.

    Stacks all channels (primary first), aligns the sample counts, and updates
    ``board.OASISData``, ``board.t``, ``board.voltage_range``, and
    ``board.channel_labels`` in place.
    """
    if board.OASISData is None or board.t is None:
        raise RuntimeError(tr("err.no_merge_data"))
    if not additional_sources:
        return {
            "board_count": 1,
            "total_channels": int(np.asarray(board.OASISData).shape[0]),
            "samples": int(np.asarray(board.OASISData).shape[1]),
        }

    blocks = [np.asarray(board.OASISData, dtype=float)]
    times = [np.asarray(board.t, dtype=float)]
    labels = [str(primary_label)]
    voltage_ranges = list(np.asarray(board.voltage_range, dtype=float).flatten())

    for source in additional_sources:
        offline = OasisBoard(mode="offline")
        offline.load_from_files(
            meta_path=source["meta_path"],
            raw_path=source.get("raw_path"),
            pretrig_raw_path=source.get("pretrig_raw_path"),
            print_log=lambda *_: None,
        )
        blocks.append(np.asarray(offline.OASISData, dtype=float))
        times.append(np.asarray(offline.t, dtype=float))
        voltage_ranges.extend(np.asarray(offline.voltage_range, dtype=float).flatten())
        label = source.get("device_name") or source.get("port") or f"board_{len(labels) + 1}"
        labels.append(str(label))

    lengths = [block.shape[1] for block in blocks]
    if align == "pad":
        target = int(max(lengths))
        aligned = []
        for block in blocks:
            if block.shape[1] < target:
                pad = target - block.shape[1]
                block = np.pad(block, ((0, 0), (0, pad)), mode="constant", constant_values=np.nan)
            aligned.append(block)
        time_axis = times[0]
        if time_axis.shape[0] < target:
            fs = float(board.f_sample if board.f_sample else 1.0)
            time_axis = np.arange(target, dtype=float) / fs
        else:
            time_axis = time_axis[:target]
    else:
        target = int(min(lengths))
        aligned = [block[:, :target] for block in blocks]
        time_axis = times[0][:target]

    stacked = np.stack(aligned, axis=0)
    flattened = stacked.reshape(stacked.shape[0] * stacked.shape[1], stacked.shape[2])
    board.OASISData = flattened
    board.t = time_axis
    if len(voltage_ranges) >= flattened.shape[0]:
        board.voltage_range = voltage_ranges[: flattened.shape[0]]

    board.channel_labels = []
    channels_per_board = int(stacked.shape[1])
    for label in labels:
        for channel_idx in range(channels_per_board):
            board.channel_labels.append(f"{label}:CH{channel_idx + 1}")

    return {
        "board_count": int(stacked.shape[0]),
        "total_channels": int(flattened.shape[0]),
        "samples": int(flattened.shape[1]),
    }
