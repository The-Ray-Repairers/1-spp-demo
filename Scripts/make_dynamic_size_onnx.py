"""Make a fixed-size Ray Repair export (export_ue.py, Direct or KPN head) run at any H x W.

export_ue.py traces the model at one resolution, so the input/output shapes are fixed and the U-Net's
pad-to-a-multiple-of-16 and the final crop use the export height and width as constants. Everything
else (including the KPN head) already takes its sizes from the tensors. This script:

  * makes ue_buffers / denoised_rgb [1, C, height, width] with symbolic height and width, and
  * replaces each integer Constant equal to the export height or width with the matching dimension
    of Shape(ue_buffers), so padding and cropping follow the actual input.

With --check, the result must match the original exactly at the export size, and, given --reference
(an export of the same checkpoint at another size, e.g. the 640x360 file), must match that file at its
size too. The pass (SL.Denoiser.Method 5/6) resizes dynamic models to the view rect, so they also run
in an editor viewport of any size.

    python Scripts/make_dynamic_size_onnx.py Direct_1920x1080.onnx Direct.onnx --check --reference Direct_640x360.onnx
"""
import argparse

import numpy as np
import onnx
from onnx import TensorProto, helper, numpy_helper


def make_dynamic(model: onnx.ModelProto) -> list[str]:
    g = model.graph
    inp = next(i for i in g.input if i.name == "ue_buffers")
    dims = inp.type.tensor_type.shape.dim
    H, W = dims[2].dim_value, dims[3].dim_value
    if not H or not W:
        raise SystemExit("ue_buffers already has a dynamic height/width")

    # Only the scalar pad/crop constants can be rewritten. Anything else sized by the export (fixed resize targets,
    # pooling matrices such as the upscale exports' energy=tile colour fix) would stay wrong at other sizes.
    blockers = []
    for n in g.node:
        if n.op_type != "Constant":
            continue
        v = numpy_helper.to_array(n.attribute[0].t)
        if v.size > 1 and v.ndim >= 2 and ({H, W} & set(v.shape)):
            blockers.append(f"{n.name}: constant of shape {list(v.shape)}")
        elif v.size > 1 and v.dtype.kind in "iu" and v.ndim == 1 and v.size <= 8 and {H, W} <= set(int(x) for x in v):
            blockers.append(f"{n.name}: size constant {v.tolist()}")
    for i in g.initializer:
        if {H, W} & set(i.dims):
            blockers.append(f"{i.name}: initializer of shape {list(i.dims)}")
    if blockers:
        raise SystemExit("this export has size-dependent pieces that cannot be made dynamic:\n  " + "\n  ".join(blockers[:8]))

    replaced = []
    new_nodes = [
        helper.make_node("Shape", ["ue_buffers"], ["/dyn/shape"]),
    ]
    for axis, name in ((2, "h"), (3, "w")):
        new_nodes.append(helper.make_node("Constant", [], [f"/dyn/axis_{name}"],
                                          value=numpy_helper.from_array(np.array([axis], np.int64))))
        new_nodes.append(helper.make_node("Gather", ["/dyn/shape", f"/dyn/axis_{name}"], [f"/dyn/{name}_1d"], axis=0))
        new_nodes.append(helper.make_node("Squeeze", [f"/dyn/{name}_1d"], [f"/dyn/{name}_0d"]))

    for i, n in enumerate(list(g.node)):
        if n.op_type != "Constant":
            continue
        t = n.attribute[0].t
        if t.data_type != TensorProto.INT64:
            continue
        v = numpy_helper.to_array(t)
        if v.size != 1 or int(v.flatten()[0]) not in (H, W):
            continue
        which = "h" if int(v.flatten()[0]) == H else "w"
        if H == W:
            raise SystemExit("square export: cannot tell height from width constants")
        src = f"/dyn/{which}_0d" if v.ndim == 0 else f"/dyn/{which}_1d"
        g.node[i].CopyFrom(helper.make_node("Identity", [src], [n.output[0]], name=n.name + "/dyn"))
        replaced.append(f"{n.name} ({int(v.flatten()[0])} -> {which})")

    for k, node in enumerate(new_nodes):
        g.node.insert(k, node)
    for t in (inp, next(o for o in g.output if o.name == "denoised_rgb")):
        d = t.type.tensor_type.shape.dim
        d[2].ClearField("dim_value"); d[2].dim_param = "height"
        d[3].ClearField("dim_value"); d[3].dim_param = "width"
    del g.value_info[:]
    meta = {p.key: p for p in model.metadata_props}
    if "rayrepair_resolution" in meta:
        meta["rayrepair_resolution"].value = "dynamic"
    else:
        model.metadata_props.add(key="rayrepair_resolution", value="dynamic")
    model.metadata_props.add(key="rayrepair_dynamic_size", value=f"from {W}x{H}: {len(replaced)} size constants (make_dynamic_size_onnx.py)")
    return replaced


def plausible(h: int, w: int, seed: int = 0) -> np.ndarray:
    """Format v1 ue_buffers: noisy HDR colour, base colour, world normal, depth (cm)."""
    g = np.random.default_rng(seed)
    color = (g.random((1, 3, h, w)) ** 4 * 8).astype(np.float32)
    base = g.random((1, 3, h, w)).astype(np.float32)
    n = g.standard_normal((1, 3, h, w))
    n /= np.linalg.norm(n, axis=1, keepdims=True)
    depth = (g.random((1, 1, h, w)) * 5000 + 10).astype(np.float32)
    return np.concatenate([color, base, n.astype(np.float32), depth], axis=1)


def run(model_or_path, x):
    import onnxruntime as ort  # noqa: PLC0415

    src = model_or_path.SerializeToString() if isinstance(model_or_path, onnx.ModelProto) else model_or_path
    return ort.InferenceSession(src, providers=["CPUExecutionProvider"]).run(["denoised_rgb"], {"ue_buffers": x})[0]


def main() -> None:
    p = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    p.add_argument("src")
    p.add_argument("dst")
    p.add_argument("--check", action="store_true", help="compare with the original (needs onnxruntime)")
    p.add_argument("--reference", nargs="*", default=[], help="fixed-size exports of the same checkpoint at other sizes")
    args = p.parse_args()

    original = onnx.load(args.src)
    dims = next(i for i in original.graph.input if i.name == "ue_buffers").type.tensor_type.shape.dim
    H, W = dims[2].dim_value, dims[3].dim_value
    model = onnx.load(args.src)
    for r in make_dynamic(model):
        print("dynamic:", r)
    onnx.checker.check_model(model, full_check=True)
    onnx.save(model, args.dst)
    print(f"wrote {args.dst}: ue_buffers [1,10,height,width] -> denoised_rgb [1,3,height,width]")

    if args.check:
        x = plausible(H, W)
        a, b = run(args.src, x), run(model, x)
        print(f"check {W}x{H} vs original: identical={np.array_equal(a, b)} max diff {np.abs(a - b).max():.3g}")
        assert np.abs(a - b).max() <= 1e-6 * max(1.0, np.abs(a).max())
        for ref in args.reference:
            rd = next(i for i in onnx.load(ref).graph.input if i.name == "ue_buffers").type.tensor_type.shape.dim
            rh, rw = rd[2].dim_value, rd[3].dim_value
            x = plausible(rh, rw, 1)
            a, b = run(ref, x), run(model, x)
            print(f"check {rw}x{rh} vs {ref}: identical={np.array_equal(a, b)} max diff {np.abs(a - b).max():.3g}")
            assert np.abs(a - b).max() <= 1e-5 * max(1.0, np.abs(a).max())
        for h, w in ((710, 1580), (1001, 1703)):
            y = run(model, plausible(h, w, 2))
            assert y.shape == (1, 3, h, w) and np.isfinite(y).all()
            print(f"check {w}x{h}: runs, finite")


if __name__ == "__main__":
    main()
