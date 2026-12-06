// Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

#pragma once
#include "Modules/ModuleManager.h"
#include "Containers/Ticker.h"

class FToolBarBuilder;
class FMenuBuilder;

class FConsoleCommandPanelModule : public IModuleInterface
{
public:

	/** IModuleInterface implementation */
	virtual void StartupModule() override;
	virtual void ShutdownModule() override;
	
	/** This function will be bound to Command (by default it will bring up plugin window) */
	void PluginButtonClicked();
	void LoadDefaultCommands();
private:

	void RegisterMenus();

	TSharedRef<class SDockTab> OnSpawnPluginTab(const class FSpawnTabArgs& SpawnTabArgs);

	/** Editor map opened: schedule the commands that are flagged as auto-start. */
	void OnEditorMapOpened(const FString& Filename, bool bAsTemplate);

	/** Editor finished initializing: schedule the commands that are flagged as auto-start. */
	void OnEditorInitialized(double Duration);

	/** Defers the auto-start commands to the next tick so the editor world is guaranteed to exist. */
	void ScheduleAutoRunCommands();

	/** Executes every command flagged as auto-start, at most once per editor session. */
	void ExecuteAutoRunCommands();

private:
	TSharedPtr<class FUICommandList> PluginCommands;

private:
	TSharedPtr<class SListView<TSharedPtr<struct FConsoleCommand>>> CommandListView;

	/** Handle of the pending one-shot ticker that runs the auto-start commands. */
	FTSTicker::FDelegateHandle AutoRunTickerHandle;

	/** True once the auto-start commands have run in this editor session. */
	bool bAutoRunCommandsExecuted = false;

};
