"""Move fp16 -> fp32 Casts below the Slice chains that consume them, so DirectML accepts fp16 exports.

The fp16 Ray Repair motion export (rayrepair_precision = "fp16 network ..., fp32 I/O") casts the
head convolution back to fp32 and then crops it:

    Conv(fp16) -> Cast(fp32) -> Slice -> Slice -> Exp -> Sub -> ...

DirectML's graph fusion (ONNX Runtime 1.24 / DirectML 1.15, as shipped with UE 5.8's NNERuntimeORT)
rejects that pattern: session creation fails with "DmlGraphFusionHelper.cpp(588) ... 80070057 The
parameter is incorrect", so SL.Denoiser.Method 7 cannot create its DirectML model instance. This
rewrite crops first and casts after:

    Conv(fp16) -> Slice -> Slice -> Cast(fp32) -> Exp -> ...

Slicing is exact in either precision and Cast is elementwise, so the model computes the same thing.
(ONNX Runtime's CPU provider can differ by one fp16 rounding, ~6e-4 relative, because it runs fp16
Convs in fp32 and may drop the original fp16 -> fp32 round trip; DirectML runs the head in fp16
either way.)

    python Scripts/move_casts_below_slices_onnx.py in.onnx out.onnx [--check-dml]

Requires: onnx; --check-dml also needs onnxruntime-directml.
"""
import argparse

import onnx
from onnx import TensorProto


def move_casts(model: onnx.ModelProto) -> int:
    g = model.graph
    consumers = {}
    for n in g.node:
        for t in n.input:
            consumers.setdefault(t, []).append(n)
    graph_outputs = {o.name for o in g.output}
    moved = 0
    for cast in list(g.node):
        if cast.op_type != "Cast" or not any(a.name == "to" and a.i == TensorProto.FLOAT for a in cast.attribute):
            continue
        users = consumers.get(cast.output[0], [])
        if len(users) != 1 or users[0].op_type != "Slice" or cast.output[0] in graph_outputs:
            continue
        chain = [users[0]]
        while True:
            nxt = consumers.get(chain[-1].output[0], [])
            if len(nxt) == 1 and nxt[0].op_type == "Slice" and chain[-1].output[0] not in graph_outputs:
                chain.append(nxt[0])
            else:
                break
        final = chain[-1].output[0]
        # The Slices read the pre-cast tensor; their outputs get a __h suffix and the Cast keeps the old name.
        chain[0].input[0] = cast.input[0]
        for s in chain:
            s.output[0] += "__h"
        for a, b in zip(chain, chain[1:]):
            b.input[0] = a.output[0]
        cast.input[0] = chain[-1].output[0]
        cast.output[0] = final
        g.node.remove(cast)
        g.node.insert(list(g.node).index(chain[-1]) + 1, cast)  # stay topologically sorted
        print(f"moved {cast.name} below {[s.name for s in chain]}")
        moved += 1
    del g.value_info[:]
    return moved


def main() -> None:
    p = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    p.add_argument("src")
    p.add_argument("dst")
    p.add_argument("--check-dml", action="store_true", help="create a DirectML session for the result")
    args = p.parse_args()

    model = onnx.load(args.src)
    moved = move_casts(model)
    onnx.checker.check_model(model)
    entry = model.metadata_props.add()
    entry.key, entry.value = "rayrepair_dml_casts", f"moved {moved} fp16->fp32 Cast(s) below Slice (move_casts_below_slices_onnx.py)"
    onnx.save(model, args.dst)
    print(f"moved {moved} cast(s); wrote {args.dst}")

    if args.check_dml:
        import onnxruntime as ort  # noqa: PLC0415

        ort.InferenceSession(args.dst, providers=["DmlExecutionProvider"])
        print("DirectML session created")


if __name__ == "__main__":
    main()
