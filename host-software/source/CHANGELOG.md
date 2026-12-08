# Changelog
All notable changes to this project will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]
### Added
- Application icon for the GUI (`OASIS Control Panel`), with bundled multi-resolution PNGs.
- Dedicated `main.py` entry point and a new `DashboardApp` window class for launching the GUI.
- Button to store the current acquisition parameters as device defaults.
- Initial Ruff linting setup and smoke-test scaffold with Pytest.
- `conftest.py` ensures pytest discovers the new smoke tests without extra configuration.


### Changed
- GUI codebase split into modular packages (`app`, `widgets`, `utils`) replacing the monolithic `oasis_gui.gui` module.
- Console script now targets `main:main` to use the new entry point.
- Device information panel is scrollable to accommodate long metadata.
- Sampling configuration controls align horizontally for quicker review.
- Acquisition log enforces scrollbars for navigating lengthy capture output.
- Acquisition controls and log share a splitter so the log height is user-resizable.
- Project packages regrouped under `oasis_gui` so imports follow the conventional namespace layout.
- Current head now targets `oasis-api` v4.x and firmware v4 boards.
- Default serial connections now use the v4 baudrate of `1000000`.
- Package dependency is constrained to `oasis-api>=4.0.0b1,<5`.

### Deprecated
- 

### Removed
- 

### Fixed
- 

### Security
- 

## [0.9.1] - 2025-09-09
### Fixed


## [0.9.0] - 2025-09-09
- Initial public pre-1.0 release (baseline).

## [0.9.0-a2] - 2025-08-20
### Added
- pyqt 6 rewrite
- Firmware-Version v3+ required

## [PyPI-v0.2.2] - 2025-05-05
- Release for Firmware-Version v2 boards

[Unreleased]: https://gitlab.com/oasis-acquisition/oasis-gui/-/compare/v0.9.1...main
[0.9.1]:        https://gitlab.com/oasis-acquisition/oasis-gui/-/tags/v0.9.1
[0.9.0]:        https://gitlab.com/oasis-acquisition/oasis-gui/-/tags/v0.9.0
[0.9.0-a2]:     https://gitlab.com/oasis-acquisition/oasis-gui/-/tags/v0.9.0-a2
