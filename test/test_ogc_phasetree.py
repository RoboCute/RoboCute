"""Automated Vulkan GPU verification tests for OGC x PhaseTree Bidirectional Engine."""

from __future__ import annotations

import pytest

import robocute as rbc
from robocute.ogc_phasetree import (
    BODY_FLAG_MENISCUS_BLEND,
    BODY_FLAG_PLASTIC,
    BODY_FLAG_SOFT_CLAY,
    BODY_FLAG_STAMP_WORLD,
    KinematicGearSpec,
    OgcPhaseTreeWorld,
    OgcSceneBuilder,
    SOLVER_OGC_ISOTROPIC,
    SOLVER_OGC_PLANAR_DAT,
)


@pytest.fixture(scope="module")
def vk_app():
    app = rbc.app.App()
    app.init("vk", None, ".")
    assert app.ctx is not None
    return app


def test_ogc_planar_dat_zero_penetration_on_spinning_gear(vk_app) -> None:
    """OGC + Planar-DAT must achieve 0 penetrations against a spinning toothed brass gear & porcelain bowl."""
    b = OgcSceneBuilder()
    b.add_gear(KinematicGearSpec(
        center=(-0.45, 0.85, 0.0),
        major_r=0.92,
        half_thickness=0.38,
        tooth_count=10.0,
        angular_vel=-2.0,
        axis=(0.0, 0.0, 1.0),
        tooth_depth=0.22,
    ))
    b.add_clay_blob((-0.55, 2.55, 0.0), nx=2, ny=2, nz=2, spacing=0.26, rad=0.13, vel=(0.2, -1.5, 0.0))
    world = OgcPhaseTreeWorld(world_id=0, builder=b, top_dim=(24, 16, 20))

    env_pen = 0
    dyn_pen = 0
    for _ in range(45):
        st = world.step(dt=1.0 / 60.0, substeps=4, vbd_iters=8, solver_mode=SOLVER_OGC_PLANAR_DAT, enable_stamping=False)
        env_pen += st["env_pen_count"]
        dyn_pen += st["dyn_pen_count"]
    assert env_pen == 0, f"Expected 0 env penetrations, got {env_pen}"
    assert dyn_pen == 0, f"Expected 0 dyn penetrations, got {dyn_pen}"


def test_thermal_humidity_and_persistent_stamping(vk_app) -> None:
    """Water pool increases wetness; kiln ember increases firing_temp; high pressure stamps PhaseBrick."""
    b = OgcSceneBuilder()
    wet_blob = b.add_clay_blob(
        (-3.05, 0.45, 0.0), nx=2, ny=2, nz=2, spacing=0.24, rad=0.12,
        flags=BODY_FLAG_SOFT_CLAY | BODY_FLAG_PLASTIC | BODY_FLAG_MENISCUS_BLEND,
        wetness=0.10, firing=0.0,
    )
    fire_blob = b.add_clay_blob(
        (3.02, 0.52, 0.0), nx=2, ny=2, nz=2, spacing=0.24, rad=0.12,
        flags=BODY_FLAG_SOFT_CLAY | BODY_FLAG_PLASTIC | BODY_FLAG_STAMP_WORLD,
        wetness=0.20, firing=0.0,
    )
    stamp_blob = b.add_clay_blob(
        (0.0, 0.85, 0.0), nx=2, ny=2, nz=2, spacing=0.24, rad=0.13, mass_per_vert=0.75,
        flags=BODY_FLAG_SOFT_CLAY | BODY_FLAG_PLASTIC | BODY_FLAG_STAMP_WORLD,
        vel=(0.0, -3.5, 0.0), wetness=0.75,
    )
    world = OgcPhaseTreeWorld(world_id=2, builder=b, top_dim=(24, 16, 20))

    for _ in range(50):
        world.step(
            dt=1.0 / 60.0, substeps=4, vbd_iters=6,
            solver_mode=SOLVER_OGC_PLANAR_DAT,
            enable_thermal=True, enable_stamping=True,
            stamp_yield_fn=8.0, stamp_radius=0.18,
        )

    ws = world.read_body_centroid_and_state(wet_blob)
    fs = world.read_body_centroid_and_state(fire_blob)
    assert ws["mean_wetness"] > 0.45, f"Expected clay in water pool to absorb wetness, got {ws['mean_wetness']}"
    assert fs["mean_firing"] > 0.30, f"Expected clay in kiln hearth to cure/fire, got {fs['mean_firing']}"
    assert world.stamp_count > 0, "Expected high-pressure impact on wet clay mound to stamp persistent craters"


def test_fired_bridge_sags_less_than_wet_bridge(vk_app) -> None:
    """Kiln-fired ceramic bridge must support heavy brass boulder with significantly less sag than wet clay."""
    sags = {}
    for label, wet, fire in (("wet", 0.85, 0.0), ("fired", 0.05, 0.95)):
        b = OgcSceneBuilder()
        bridge = b.add_clay_bridge_ribbon(y_level=1.28, wetness=wet, firing=fire)
        b.add_brass_boulder((0.0, 2.25, 0.0), radius=0.36, mass=4.2)
        world = OgcPhaseTreeWorld(world_id=4, builder=b, top_dim=(24, 16, 20))
        min_y = 99.0
        for _ in range(60):
            world.step(dt=1.0 / 60.0, substeps=4, vbd_iters=8, solver_mode=SOLVER_OGC_PLANAR_DAT, enable_stamping=False)
            min_y = min(min_y, world.read_body_centroid_and_state(bridge)["min_y"])
        sags[label] = 1.28 - min_y
    assert sags["fired"] < sags["wet"] * 0.70, f"Fired bridge should sag much less than wet: {sags}"
