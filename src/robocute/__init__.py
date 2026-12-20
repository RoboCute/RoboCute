import os

from robocute.scene import Scene, Model, TransformComponent, RenderComponent, Entity
from robocute.animation import AnimationKeyframe, AnimationSequence, AnimationClip
from robocute.camera_controller import CameraController
from robocute.resource import (
    ResourceManager,
    ResourceHandle,
    ResourceType,
    ResourceState,
    LoadPriority,
    LoadOptions,
    create_default_material,
    load_scene_resources,
    preload_with_lod,
    batch_load_resources,
    manage_memory_budget,
    ResourceBatch,
    wait_for_resources,
)
from .rbc_ext import world
import robocute.app as app

__version__ = "0.2.4"
__author__ = "RoboCute Team"
__builtin_runtime_dir__ = (
    os.path.dirname(__file__) + "/rbc_ext/_C"
)  # Built-In Runtime Path

__all__ = [
    # Runtime & World
    "world",
    "app",
    # Scene
    "Scene",
    "Model",
    "Entity",
    "TransformComponent",
    "RenderComponent",
    "CameraController",
    # Animation
    "AnimationKeyframe",
    "AnimationSequence",
    "AnimationClip",
    # Resource Management
    "ResourceManager",
    "ResourceHandle",
    "ResourceType",
    "ResourceState",
    "LoadPriority",
    "LoadOptions",
    # Resource Utilities
    "create_default_material",
    "load_scene_resources",
    "preload_with_lod",
    "batch_load_resources",
    "manage_memory_budget",
    "ResourceBatch",
    "wait_for_resources",
    # Package metadata
    "__version__",
    "__author__",
    "__builtin_runtime_dir__",
]
