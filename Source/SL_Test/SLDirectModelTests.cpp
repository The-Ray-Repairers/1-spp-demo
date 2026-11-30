// Copyright Epic Games, Inc. All Rights Reserved.
//
// Checks the format v1 networks, Direct (SL.Denoiser.Method 5, /Game/ML/Direct) and KPN (method 6, /Game/ML/KPN),
// and their full-resolution exports (methods 8 and 9, /Game/ML/Direct_FullRes and /Game/ML/KPN_FullRes),
// the way the pass runs them: on NNERuntimeORTDml through RDG, against NNERuntimeORTCpu on the same format v1
// input. Fixed-size models run at their size; dynamic ones at export and editor viewport sizes. Needs a D3D12
// RHI (for example -RenderOffscreen -dx12); under -nullrhi the DirectML half is skipped with a warning.

#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#include "Math/RandomStream.h"
#include "NNE.h"
#include "NNEModelData.h"
#include "NNERuntimeCPU.h"
#include "NNERuntimeRDG.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RenderingThread.h"
#include "RHIGPUReadback.h"

namespace SLDirectModelTest
{
	constexpr int32 RawChannels = 10;
	constexpr int32 OutChannels = 3;

	/** ue_buffers in the format v1 encoding SLRayRepairPreprocess.usf writes for method 5. */
	TArray<float> MakeInput(int32 W, int32 H, int32 Seed)
	{
		FRandomStream Rng(Seed);
		const int32 Plane = W * H;
		TArray<float> X;
		X.SetNumZeroed(RawChannels * Plane);
		for (int32 y = 0; y < H; ++y)
		{
			for (int32 x = 0; x < W; ++x)
			{
				const int32 I = y * W + x;
				const float Light = 0.2f + 2.f * FMath::Abs(FMath::Sin(x * 0.02f) * FMath::Cos(y * 0.03f));
				const FVector3f Albedo(0.2f + 0.6f * (x % 64) / 64.f, 0.5f, 0.3f + 0.5f * (y % 32) / 32.f);
				for (int32 c = 0; c < 3; ++c)
				{
					// 1 spp-like noise with occasional fireflies on top of smooth lighting.
					const float Noise = Rng.FRand() < 0.002f ? 200.f : -FMath::Loge(FMath::Max(Rng.FRand(), 1e-4f));
					X[c * Plane + I] = Albedo[c] * Light * Noise;
					X[(3 + c) * Plane + I] = Albedo[c];
				}
				// World-space unit normal (a floor tilting across the image) and z-depth in cm, sky band at the top.
				const FVector3f N = FVector3f(0.3f * FMath::Sin(x * 0.01f), 0.3f * FMath::Cos(y * 0.01f), 1.f).GetSafeNormal();
				X[6 * Plane + I] = N.X;
				X[7 * Plane + I] = N.Y;
				X[8 * Plane + I] = N.Z;
				X[9 * Plane + I] = y < H / 8 ? 1e8f : 200.f + 4000.f * x / W;
			}
		}
		return X;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSLDirectModelTest, "SL.Denoiser.DirectKPNModels",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSLDirectModelTest::RunTest(const FString& Parameters)
{
	using namespace SLDirectModelTest;

	TWeakInterfacePtr<INNERuntimeCPU> CpuRuntime = UE::NNE::GetRuntime<INNERuntimeCPU>(TEXT("NNERuntimeORTCpu"));
	if (!TestTrue(TEXT("NNERuntimeORTCpu available"), CpuRuntime.IsValid())) return false;
	TWeakInterfacePtr<INNERuntimeRDG> DmlRuntime = UE::NNE::GetRuntime<INNERuntimeRDG>(TEXT("NNERuntimeORTDml"));
	if (!DmlRuntime.IsValid())
	{
		AddWarning(TEXT("NNERuntimeORTDml unavailable (no D3D12 RHI?); only the CPU runtime was checked"));
	}

	for (const TCHAR* Network : { TEXT("Direct"), TEXT("KPN"), TEXT("Direct_FullRes"), TEXT("KPN_FullRes") })
	{
	const FString Asset = FString::Printf(TEXT("/Game/ML/%s"), Network);
	UNNEModelData* ModelData = LoadObject<UNNEModelData>(nullptr, *(Asset + TEXT(".") + FPaths::GetBaseFilename(Asset)));
	if (!TestNotNull(Asset + TEXT(" loads"), ModelData)) continue;

	// ---- Signature: one ue_buffers [1, 10, H, W] input (fixed or dynamic H, W), one denoised_rgb output ----
	TSharedPtr<UE::NNE::IModelCPU> CpuModel = CpuRuntime->CreateModelCPU(ModelData);
	TSharedPtr<UE::NNE::IModelInstanceCPU> Cpu = CpuModel.IsValid() ? CpuModel->CreateModelInstanceCPU() : nullptr;
	if (!TestTrue(Asset + TEXT(" CPU model instance"), Cpu.IsValid())) continue;
	const TConstArrayView<UE::NNE::FTensorDesc> InDescs = Cpu->GetInputTensorDescs();
	const TConstArrayView<UE::NNE::FTensorDesc> OutDescs = Cpu->GetOutputTensorDescs();
	if (!TestTrue(Asset + TEXT(" has one input and one output"), InDescs.Num() == 1 && OutDescs.Num() == 1)) continue;
	const TConstArrayView<int32> Dims = InDescs[0].GetShape().GetData();
	if (!TestTrue(Asset + TEXT(" input is ue_buffers [1, 10, H, W]"),
		InDescs[0].GetName() == TEXT("ue_buffers") && Dims.Num() == 4 && Dims[1] == RawChannels)) continue;
	TestEqual(Asset + TEXT(" output is denoised_rgb"), OutDescs[0].GetName(), FString(TEXT("denoised_rgb")));
	const bool bDynamic = Dims[2] < 0 || Dims[3] < 0;
	// Dynamic models: export sizes, a play-in-editor viewport, and a PIE window with a 2-pixel border.
	// Fixed-size models: their own size (the pass runs them on a centred crop of larger views).
	TArray<FIntPoint> Sizes;
	if (bDynamic) Sizes = { FIntPoint(1920, 1080), FIntPoint(640, 360), FIntPoint(1580, 710), FIntPoint(1920, 1082) };
	else Sizes = { FIntPoint(Dims[3], Dims[2]) };
	AddInfo(FString::Printf(TEXT("%s: %s input"), *Asset, bDynamic ? TEXT("dynamic") : *FString::Printf(TEXT("fixed %dx%d"), Dims[3], Dims[2])));

	TSharedPtr<UE::NNE::IModelInstanceRDG> Dml;
	if (DmlRuntime.IsValid())
	{
		TSharedPtr<UE::NNE::IModelRDG> DmlModel = DmlRuntime->CreateModelRDG(ModelData);
		Dml = DmlModel.IsValid() ? DmlModel->CreateModelInstanceRDG() : nullptr;
		TestTrue(Asset + TEXT(" DirectML model instance"), Dml.IsValid());
	}

	for (const FIntPoint Size : Sizes)
	{
		const int32 W = Size.X, H = Size.Y;
		const FString Tag = FString::Printf(TEXT("%s %dx%d"), *Asset, W, H);

		const TArray<float> In = MakeInput(W, H, W + H);
		TArray<float> Ref;
		Ref.SetNumZeroed(OutChannels * W * H);
		TArray<UE::NNE::FTensorShape> InShapes = { UE::NNE::FTensorShape::Make({ 1u, (uint32)RawChannels, (uint32)H, (uint32)W }) };
		if (!TestTrue(Tag + TEXT(" CPU SetInputTensorShapes"), Cpu->SetInputTensorShapes(InShapes) == UE::NNE::EResultStatus::Ok)) continue;
		UE::NNE::FTensorBindingCPU InBinding{ const_cast<float*>(In.GetData()), (uint64)In.Num() * sizeof(float) };
		UE::NNE::FTensorBindingCPU OutBinding{ Ref.GetData(), (uint64)Ref.Num() * sizeof(float) };
		if (!TestTrue(Tag + TEXT(" CPU RunSync"), Cpu->RunSync({ InBinding }, { OutBinding }) == UE::NNE::IModelInstanceCPU::ERunSyncStatus::Ok)) continue;

		float RefMax = 0.f;
		bool bRefValid = true;
		for (float V : Ref) { bRefValid &= FMath::IsFinite(V) && V >= 0.f; RefMax = FMath::Max(RefMax, V); }
		TestTrue(Tag + TEXT(" CPU output finite and nonnegative"), bRefValid);
		TestTrue(Tag + TEXT(" CPU output not all zero"), RefMax > 0.f);

		// ---- DirectML through RDG, as FSLDenoiserRayRepair runs it ----
		if (!Dml.IsValid()) continue;

		TArray<float> Out;
		Out.SetNumZeroed(Ref.Num());
		bool bShapesOk = false, bEnqueueOk = false;
		double GpuMs = 0.0;
		ENQUEUE_RENDER_COMMAND(SLDirectModelTestRun)([&](FRHICommandListImmediate& RHICmdList)
		{
			bShapesOk = Dml->SetInputTensorShapes(InShapes) == UE::NNE::EResultStatus::Ok;
			if (!bShapesOk) return;

			FRDGBuilder GraphBuilder(RHICmdList);
			FRDGBufferRef InBuffer = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateBufferDesc(sizeof(float), In.Num()), TEXT("DirectTest.In"));
			FRDGBufferRef OutBuffer = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateBufferDesc(sizeof(float), Out.Num()), TEXT("DirectTest.Out"));
			GraphBuilder.QueueBufferUpload(InBuffer, In.GetData(), In.Num() * sizeof(float));

			UE::NNE::FTensorBindingRDG InRDG; InRDG.Buffer = InBuffer;
			UE::NNE::FTensorBindingRDG OutRDG; OutRDG.Buffer = OutBuffer;
			bEnqueueOk = Dml->EnqueueRDG(GraphBuilder, { InRDG }, { OutRDG }) == UE::NNE::EResultStatus::Ok;

			FRHIGPUBufferReadback Readback(TEXT("DirectTest.Readback"));
			const uint32 NumBytes = Out.Num() * sizeof(float);
			AddEnqueueCopyPass(GraphBuilder, &Readback, OutBuffer, NumBytes);
			const double Start = FPlatformTime::Seconds();
			GraphBuilder.Execute();
			RHICmdList.SubmitAndBlockUntilGPUIdle();
			GpuMs = (FPlatformTime::Seconds() - Start) * 1000.0;
			if (bEnqueueOk && Readback.IsReady())
			{
				FMemory::Memcpy(Out.GetData(), Readback.Lock(NumBytes), NumBytes);
				Readback.Unlock();
			}
			else
			{
				bEnqueueOk = false;
			}
		});
		FlushRenderingCommands();

		if (!TestTrue(Tag + TEXT(" DirectML SetInputTensorShapes"), bShapesOk)) continue;
		if (!TestTrue(Tag + TEXT(" DirectML EnqueueRDG + readback"), bEnqueueOk)) continue;

		double MaxDiff = 0.0, SumDiff = 0.0;
		bool bValid = true;
		for (int32 i = 0; i < Out.Num(); ++i)
		{
			bValid &= FMath::IsFinite(Out[i]) && Out[i] >= 0.f;
			const double D = FMath::Abs((double)Out[i] - Ref[i]);
			MaxDiff = FMath::Max(MaxDiff, D);
			SumDiff += D;
		}
		const double RelMax = MaxDiff / FMath::Max((double)RefMax, 1e-6);
		AddInfo(FString::Printf(TEXT("%s: DirectML vs CPU max abs diff %.3g (%.2e of output max %.3g), mean %.3g; run incl. upload/readback %.1f ms"),
			*Tag, MaxDiff, RelMax, RefMax, SumDiff / Out.Num(), GpuMs));
		TestTrue(Tag + TEXT(" DirectML output finite and nonnegative"), bValid);
		TestTrue(Tag + TEXT(" DirectML matches CPU (max diff < 1% of output range)"), RelMax < 1e-2);
	}
	}
	return true;
}

#endif
