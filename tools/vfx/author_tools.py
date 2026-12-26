"""Explicit allowlist shared by the one-shot Codex client and the restricted MCP server."""

TOOLS = (
    "describe_vocabulary", "create_effect", "load_effect", "save_effect", "list_effects",
    "inspect_graph", "inspect_node", "create_layer", "create_node", "delete_node",
    "duplicate_layer", "set_parameter", "set_parameters", "get_parameter", "set_keyframe",
    "list_controls", "set_control", "reset_controls", "generate_default_controls",
    "connect_nodes", "disconnect_nodes", "set_timeline_phase", "simulate", "render_frame",
    "render_preview", "inspect_statistics", "evaluate_effect", "undo", "redo", "get_effect_json",
)
