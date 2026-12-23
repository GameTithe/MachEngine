"""ComfyUI API graph for Pixal3D Multiview, adapted from Comfy-Org/workflow_templates
templates/3d_pixal3d_multi_views.json at eabca39e45ea28b45ebba760e0d39aad3433acfb.
Node IDs follow that template for comparison. No frontend or custom nodes required.
"""

VIEWS = ("front", "left", "back", "right")
EXPORT = "372"


def graph(names: list[str], seed: int, resolution: int, texture: int, *,
          remove_background: bool = False) -> dict:
    """Convert four uploaded views to a GLB. Use RGBA PNGs or enable BiRefNet.

    Read history[prompt_id]["outputs"][EXPORT]["3d"][0] to locate the saved GLB.
    Set texture=0 for geometry only, skipping the texture VAE and UV packing.
    """
    if len(names) != 4 or not all(isinstance(name, str) and name for name in names):
        raise ValueError("Expected four filenames ordered front, left, back, right")
    if not 0 <= seed < 2**64:
        raise ValueError("Seed must be an unsigned 64-bit integer")
    if resolution not in (1024, 1536):
        raise ValueError("Pixal3D multiview resolution must be 1024 or 1536")
    if texture not in (0, 512, 1024, 2048, 4096):
        raise ValueError("Texture size must be 0, 512, 1024, 2048 or 4096")

    nodes = {}

    def add(key, kind, **inputs):
        nodes[str(key)] = {"class_type": kind, "inputs": inputs}
        return [str(key), 0]

    def slot(link, index):
        return [link[0], index]

    def sample(key, model, stage, offset, latent=None, *, steps=12, cfg=7.5, scheduler="normal"):
        return add(key, "KSampler", model=model, seed=(seed + offset) % 2**64,
                   positive=stage, negative=slot(stage, 1), latent_image=latent or slot(stage, 2),
                   steps=steps, cfg=cfg, sampler_name="euler", scheduler=scheduler, denoise=1.0)

    if remove_background:
        bg = add(193, "LoadBackgroundRemovalModel", bg_removal_name="birefnet.safetensors")
    views = {}
    for i, (view, name) in enumerate(zip(VIEWS, names)):
        image = add(400 + i, "LoadImage", image=name)
        if remove_background:
            mask = add(410 + i, "RemoveBackground", bg_removal_model=bg, image=image)
        else:
            # ComfyUI exposes transparency rather than opacity as the LoadImage mask.
            mask = add(410 + i, "InvertMask", mask=slot(image, 1))
        views[view] = add(420 + i, "ImageCropToMask", images=image, masks=mask,
                          width=1024, height=1024, pad_factor=1.1, grow_mask=0,
                          background="#000000")

    vision = add(15, "CLIPVisionLoader", clip_name="dino_v3_L_naf_fp32.safetensors")
    cond = add(324, "Pixal3DMultiViewConditioning", clip_vision_model=vision, fov=20.0, **views)
    model = add(319, "UNETLoader", unet_name="pixal3d_multiview_int8_convrot.safetensors",
                weight_dtype="default")
    shape_vae = add(117, "VAELoader", vae_name="trellis_2_shape_vae_bf16.safetensors")

    structure = add(199, "CFGOverride", model=model, cfg=1.0, start_percent=0.667, end_percent=1.0)
    structure = add(125, "RescaleCFG", model=structure, multiplier=0.7)
    structure = add(108, "ModelSamplingSD3", model=structure, shift=5.0)
    empty = add(87, "EmptyTrellis2LatentStructure", batch_size=1)
    coarse = sample(3, structure, cond, 14, empty)
    voxel = add(119, "VaeDecodeStructureTrellis2", samples=coarse, vae=shape_vae, resolution="32")

    shape = add(279, "CFGOverride", model=model, cfg=1.0, start_percent=0.769, end_percent=1.0)
    shape = add(126, "RescaleCFG", model=shape, multiplier=0.5)
    stage = add(91, "Trellis2ShapeStage", positive=cond, negative=slot(cond, 1), voxel=voxel)
    low = sample(18, shape, stage, 0, steps=20)
    high = add(94, "Trellis2UpsampleStage", positive=stage, negative=slot(stage, 1),
               shape_latent=low, vae=shape_vae, target_resolution=resolution)
    latent = sample(23, shape, high, 0, scheduler="simple")
    raw = add(92, "VaeDecodeShapeTrellis", samples=latent, vae=shape_vae)

    # Limit remeshing and UV memory separately from the inference resolution on 12 GB GPUs.
    closed = add(241, "RemeshMesh", mesh=raw, resolution=512, sign_mode="solid",
                 band=1.0, project_back=0.0, fix_poles=False, smooth_iters=0,
                 drop_small_components=0.001, precluster_max_verts=4_000_000,
                 **{"sign_mode.fill": 20.0, "sign_mode.qef": False})
    mesh = add(186, "DecimateMesh", mesh=closed, target_face_count=150_000,
               placement_mode="midpoint")
    mesh = add(238, "MeshSmoothNormals", mesh=mesh, crease_angle=180.0)
    if texture:
        texture_vae = add(118, "VAELoader", vae_name="trellis_2_texture_vae_bf16.safetensors")
        paint = add(98, "Trellis2TextureStage", positive=high, negative=slot(high, 1),
                    shape_latent=latent)
        colors = add(93, "VaeDecodeTextureTrellis", samples=sample(12, model, paint, 1, cfg=1.0),
                     vae=texture_vae, shape_subdivides=slot(raw, 1))
        uv = add(196, "UnwrapMesh", mesh=mesh, resolution=texture, segmenter="pec",
                 padding=1, weld_distance=0.0002)
        baked = add(147, "BakeTextureFromVoxel", mesh=uv, voxel_colors=colors,
                    reference_mesh=raw, texture_size=texture)
        mesh = add(210, "ApplyTextureToMesh", mesh=uv, base_color=baked,
                   metallic=slot(baked, 1), roughness=slot(baked, 2))
    add(EXPORT, "SaveGLB", mesh=mesh, filename_prefix="3d/Mach/character")
    return nodes
