#include "BuildingFoundation.h"
#include "FortGameModeAthena.h"

#include <memcury.h>

// The exec hooks read their parameters with StepCompiledIn, which moves the stack forward. Calling the
// original exec afterwards made it read past the parameters and get default values, so the stack is
// rewound before calling an original.

void ABuildingFoundation::SetDynamicFoundationTransformHook(UObject* Context, FFrame& Stack, void* Ret)
{
	auto SavedCode = Stack.Code;
	auto SavedPropertyChain = Stack.GetPropertyChainForCompiledIn();

	FTransform NewTransform;
	Stack.StepCompiledIn(&NewTransform);

	auto BuildingFoundation = (ABuildingFoundation*)Context;

	LOG_INFO(LogDev, "SetDynamicFoundationTransformHook: {}", BuildingFoundation->GetName());

	SetFoundationTransform(BuildingFoundation, NewTransform);

	Stack.Code = SavedCode;
	Stack.GetPropertyChainForCompiledIn() = SavedPropertyChain;

	return SetDynamicFoundationTransformOriginal(Context, Stack, Ret);
}

// Finds the start of the function that contains a string reference (same approach as Erbium's finders).
static uint64 FindFoundationFunctionFromString(const wchar_t* String, bool bIsInFunc, int MaxBack)
{
	auto StringRef = Memcury::Scanner::FindStringRef(String, false, 0, bIsInFunc, false);

	if (!StringRef.IsValid())
		return 0;

	uint64 StackAlloc = 0;

	for (int i = 0; i < MaxBack; i++)
	{
		auto Ptr = (uint8_t*)(StringRef.Get() - i);

		if (Ptr[0] == 0x48 && (Ptr[1] == 0x83 || Ptr[1] == 0x81) && Ptr[2] == 0xEC) // sub rsp, ...
		{
			StackAlloc = uint64(Ptr);
			break;
		}
	}

	if (!StackAlloc)
		return 0;

	for (int i = 0; i < 2000; i++)
	{
		auto Ptr = (uint8_t*)(StackAlloc - i);

		if ((Ptr[0] == 0x48 && Ptr[1] == 0x8B && Ptr[2] == 0xC4) // mov rax, rsp
			|| (Ptr[0] == 0x48 && Ptr[1] == 0x89 && Ptr[2] == 0x5C) // mov [rsp+...], rbx
			|| (Ptr[0] == 0x40 && Ptr[1] == 0x55)) // push rbp
			return uint64(Ptr);
	}

	return 0;
}

static uint64 FindSelectAndSetupMyBuildingLevel()
{
	return FindFoundationFunctionFromString(L"ABuildingFoundation::SelectAndSetupMyBuildingLevel - Cannot get WorldManager!!", Fortnite_Version >= 19, 2000);
}

static uint64 FindStreamInMyBuilding()
{
	if (auto Addr = FindFoundationFunctionFromString(L"&ABuildingFoundation::OnLevelStreamedIn", false, 0x10000))
		return Addr;

	return FindFoundationFunctionFromString(L"%s.%s trying to load invalid level %s", Fortnite_Version >= 17, 0x10000);
}

void ABuildingFoundation::SetDynamicFoundationEnabledHook(UObject* Context, FFrame& Stack, void* Ret)
{
	auto SavedCode = Stack.Code;
	auto SavedPropertyChain = Stack.GetPropertyChainForCompiledIn();

	bool bEnabled = false;
	Stack.StepCompiledIn(&bEnabled);

	auto BuildingFoundation = (ABuildingFoundation*)Context;

	static auto SelectAndSetupMyBuildingLevel = (bool (*)(ABuildingFoundation*, void*))FindSelectAndSetupMyBuildingLevel();
	static auto StreamInMyBuilding = (void (*)(ABuildingFoundation*, bool))FindStreamInMyBuilding();

	static bool bLoggedAddresses = false;

	if (!bLoggedAddresses)
	{
		bLoggedAddresses = true;
		auto Base = __int64(GetModuleHandleW(0));
		LOG_INFO(LogDev, "SelectAndSetupMyBuildingLevel: 0x{:x} StreamInMyBuilding: 0x{:x}",
			SelectAndSetupMyBuildingLevel ? __int64(SelectAndSetupMyBuildingLevel) - Base : 0, StreamInMyBuilding ? __int64(StreamInMyBuilding) - Base : 0);
	}

	if (!SelectAndSetupMyBuildingLevel || !StreamInMyBuilding)
	{
		// Previous behaviour: let Reboot show/hide it, then run the engine's exec with the same parameters.
		LOG_INFO(LogDev, "SetDynamicFoundationEnabledHook (fallback): {} {}", BuildingFoundation->GetName(), bEnabled);
		ShowFoundation(BuildingFoundation, bEnabled);

		Stack.Code = SavedCode;
		Stack.GetPropertyChainForCompiledIn() = SavedPropertyChain;
		return SetDynamicFoundationEnabledOriginal(Context, Stack, Ret);
	}

	// We replace the engine's exec (like Erbium): finish reading the parameters ourselves (P_FINISH).
	if (Stack.Code)
		Stack.Code++;

	static auto bFoundationEnabledOffset = BuildingFoundation->GetOffset("bFoundationEnabled", false);

	if (bFoundationEnabledOffset != -1)
	{
		static auto bFoundationEnabledFieldMask = GetFieldMask(BuildingFoundation->GetProperty("bFoundationEnabled"));
		bool bOldEnabled = ReadBitfield((PlaceholderBitfield*)(__int64(BuildingFoundation) + bFoundationEnabledOffset), bFoundationEnabledFieldMask);
		BuildingFoundation->SetBitfieldValue(bFoundationEnabledOffset, bFoundationEnabledFieldMask, bEnabled);

		static auto OnRep_FoundationEnabledFn = FindObject<UFunction>(L"/Script/FortniteGame.BuildingFoundation.OnRep_FoundationEnabled");

		if (OnRep_FoundationEnabledFn)
			BuildingFoundation->ProcessEvent(OnRep_FoundationEnabledFn, &bOldEnabled);
	}

	const uint8_t NewState = bEnabled ? 1 : 2; // EDynamicFoundationEnabledState: Enabled = 1, Disabled = 2

	static auto DynamicFoundationRepDataOffset = BuildingFoundation->GetOffset("DynamicFoundationRepData", false);

	if (DynamicFoundationRepDataOffset != -1)
	{
		static auto EnabledStateOffset = FindOffsetStruct("/Script/FortniteGame.DynamicBuildingFoundationRepData", "EnabledState");
		*(uint8_t*)(__int64(BuildingFoundation) + DynamicFoundationRepDataOffset + EnabledStateOffset) = NewState;

		static auto OnRep_DynamicFoundationRepDataFn = FindObject<UFunction>(L"/Script/FortniteGame.BuildingFoundation.OnRep_DynamicFoundationRepData");
		BuildingFoundation->ProcessEvent(OnRep_DynamicFoundationRepDataFn);
	}

	static auto FoundationEnabledStateOffset = BuildingFoundation->GetOffset("FoundationEnabledState", false);

	if (FoundationEnabledStateOffset != -1)
	{
		BuildingFoundation->Get<uint8_t>(FoundationEnabledStateOffset) = NewState;

		static auto OnRep_FoundationEnabledStateFn = FindObject<UFunction>(L"/Script/FortniteGame.BuildingFoundation.OnRep_FoundationEnabledState");

		if (OnRep_FoundationEnabledStateFn)
			BuildingFoundation->ProcessEvent(OnRep_FoundationEnabledStateFn);
	}

	// A foundation that starts disabled (the 14.60 carrier, Lobby_Foundation3) never picked its level when
	// the map loaded: pick it now, then stream it in like the engine does.
	static auto LevelToStreamOffset = BuildingFoundation->GetOffset("LevelToStream");
	bool bSetup = true;

	if (bEnabled && BuildingFoundation->Get<FName>(LevelToStreamOffset).ComparisonIndex.Value == 0)
		bSetup = SelectAndSetupMyBuildingLevel(BuildingFoundation, nullptr);

	LOG_INFO(LogDev, "SetDynamicFoundationEnabledHook: {} {} (setup: {}, level: {})", BuildingFoundation->GetName(), bEnabled, bSetup,
		BuildingFoundation->Get<FName>(LevelToStreamOffset).ToString());

	if (bSetup)
		StreamInMyBuilding(BuildingFoundation, false);

	BuildingFoundation->FlushNetDormancy();
	BuildingFoundation->ForceNetUpdate();
}
