def test_dashboard_app_imports():
    from oasis_gui.app import DashboardApp  # noqa: F401


def test_main_callable():
    from oasis_gui.main import main

    assert callable(main)
