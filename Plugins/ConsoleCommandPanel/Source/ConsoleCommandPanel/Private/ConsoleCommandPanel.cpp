// Copyright 2026 GlimmerWorks Studio. All Rights Reserved.
#include "ConsoleCommandPanel.h"
#include "ConsoleCommandPanelStyle.h"
#include "ConsoleCommandPanelCommands.h"
#include "ConsoleCommandPanelSettings.h"
#include "LevelEditor.h"
#include "Widgets/Docking/SDockTab.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Input/SSuggestionTextBox.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Views/SListView.h"
#include "Editor.h"
#include "ToolMenus.h"
#include "Toolkits/FConsoleCommandExecutor.h"
#include "HAL/IConsoleManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Interfaces/IPluginManager.h"
#include "UObject/UnrealType.h"

static const FName ConsoleCommandPanelTabName("ConsoleCommandPanel");

DEFINE_LOG_CATEGORY_STATIC(LogConsoleCommandPanel, Log, All);

#define LOCTEXT_NAMESPACE "FConsoleCommandPanelModule"

namespace
{
    void GetConsoleSuggestions(const FString& Input, TArray<FString>& OutSuggestions)
    {
        FConsoleCommandExecutor Executor;
        TArray<FConsoleSuggestion> Suggestions;
        Executor.GetSuggestedCompletions(*Input, Suggestions);

        for (const FConsoleSuggestion& S : Suggestions)
        {
            OutSuggestions.Add(S.Name);  // ��Ϊ S.Name
        }
    }

    /** Label of the per-command auto-start button. */
    FText GetAutoRunButtonLabel(bool bAutoRun)
    {
        return FText::FromString(bAutoRun ? TEXT("Auto: On") : TEXT("Auto: Off"));
    }

    /** Tooltip of the per-command auto-start button. */
    FString GetAutoRunToolTip(bool bAutoRun)
    {
        return bAutoRun
            ? FString(TEXT("Auto-start: ON - this command is executed automatically when the editor starts.\nClick to turn auto-start off."))
            : FString(TEXT("Auto-start: OFF - this command only runs when you click Run.\nClick to execute it automatically at editor startup."));
    }
}
void FConsoleCommandPanelModule::LoadDefaultCommands()
{
    if (!UObjectInitialized() || IsEngineExitRequested()) return;
    UConsoleCommandPanelSettings* Settings = GetMutableDefault<UConsoleCommandPanelSettings>();
    if (!Settings) return;

    UE_LOG(LogConsoleCommandPanel, Verbose, TEXT("Startup command list: %d command(s) (project config takes precedence over plugin defaults)."), Settings->Commands.Num());

    // �û��ѱ�������þͲ�����
    if (Settings->Commands.Num() > 0) return;

    TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("ConsoleCommandPanel"));
    if (!Plugin.IsValid()) return;

    const FString IniPath = FPaths::Combine(
        Plugin->GetBaseDir(), TEXT("Config/DefaultConsoleCommandPanel.ini"));

    TArray<FString> Lines;
    if (!FFileHelper::LoadFileToStringArray(Lines, *IniPath)) return;

    UScriptStruct* Struct = FConsoleCommand::StaticStruct();

    for (FString Line : Lines)
    {
        Line.TrimStartAndEndInline();
        if (!Line.StartsWith(TEXT("+Commands="))) continue;

        FString Payload = Line.RightChop(10); // ȥ�� "+Commands="

        FConsoleCommand Cmd;
        const TCHAR* Result = Struct->ImportText(
            *Payload, &Cmd, nullptr, PPF_None, nullptr, Struct->GetName());

        if (Result)
        {
            Settings->Commands.Add(Cmd);
        }
    }

    UE_LOG(LogConsoleCommandPanel, Verbose, TEXT("Loaded %d default command(s) from %s."), Settings->Commands.Num(), *IniPath);

}

void FConsoleCommandPanelModule::OnEditorMapOpened(const FString& /*Filename*/, bool /*bAsTemplate*/)
{
    ScheduleAutoRunCommands();
}

void FConsoleCommandPanelModule::OnEditorInitialized(double /*Duration*/)
{
    ScheduleAutoRunCommands();
}

void FConsoleCommandPanelModule::ScheduleAutoRunCommands()
{
    if (bAutoRunCommandsExecuted || IsEngineExitRequested())
    {
        return;
    }

    // Already scheduled; if the editor world was not ready the next map-open event re-schedules it.
    if (AutoRunTickerHandle.IsValid())
    {
        return;
    }

    // Wait one tick: at map-open time the level editor viewports may not be registered yet,
    // which commands such as "viewmode ..." or "show ..." rely on.
    AutoRunTickerHandle = FTSTicker::GetCoreTicker().AddTicker(
        FTickerDelegate::CreateLambda([this](float) -> bool
        {
            AutoRunTickerHandle.Reset();
            ExecuteAutoRunCommands();
            return false; // one-shot
        }));
}

void FConsoleCommandPanelModule::ExecuteAutoRunCommands()
{
    if (bAutoRunCommandsExecuted || IsEngineExitRequested() || !GEditor)
    {
        return;
    }

    UConsoleCommandPanelSettings* Settings = GetMutableDefault<UConsoleCommandPanelSettings>();
    if (!Settings)
    {
        return;
    }

    UWorld* EditorWorld = GEditor->GetEditorWorldContext().World();
    if (!EditorWorld)
    {
        // No world to exec against yet - try again the next time a map is opened.
        return;
    }

    // Work on a snapshot: a command is allowed to add/remove entries in the settings array.
    const TArray<FConsoleCommand> Snapshot = Settings->Commands;

    int32 AutoRunCount = 0;
    for (const FConsoleCommand& Cmd : Snapshot)
    {
        if (Cmd.bAutoRun && !Cmd.Command.TrimStartAndEnd().IsEmpty())
        {
            ++AutoRunCount;
        }
    }
    UE_LOG(LogConsoleCommandPanel, Verbose, TEXT("%d of %d command(s) are flagged as auto-start."), AutoRunCount, Snapshot.Num());

    int32 ExecutedCount = 0;
    for (const FConsoleCommand& Cmd : Snapshot)
    {
        if (!Cmd.bAutoRun)
        {
            continue;
        }

        const FString Command = Cmd.Command.TrimStartAndEnd();
        if (Command.IsEmpty())
        {
            continue;
        }

        if (GEditor->Exec(EditorWorld, *Command))
        {
            ++ExecutedCount;
            UE_LOG(LogConsoleCommandPanel, Verbose, TEXT("Auto-started '%s' (%s)."), *Command, *Cmd.DisplayName);
        }
        else
        {
            UE_LOG(LogConsoleCommandPanel, Warning,
                TEXT("Auto-start command '%s' (display name: '%s') was not recognized."),
                *Command, *Cmd.DisplayName);
        }
    }

    bAutoRunCommandsExecuted = true;

    UE_LOG(LogConsoleCommandPanel, Verbose, TEXT("Auto-start pass finished: %d of %d command(s) executed."),
        ExecutedCount, Snapshot.Num());

    if (ExecutedCount > 0)
    {
        UE_LOG(LogConsoleCommandPanel, Log,
            TEXT("Executed %d auto-start console command(s) on editor startup."), ExecutedCount);
    }
}

void FConsoleCommandPanelModule::StartupModule()
{
    FConsoleCommandPanelStyle::Initialize();
    FConsoleCommandPanelStyle::ReloadTextures();

    FConsoleCommandPanelCommands::Register();

    PluginCommands = MakeShareable(new FUICommandList);

    PluginCommands->MapAction(
        FConsoleCommandPanelCommands::Get().OpenPluginWindow,
        FExecuteAction::CreateRaw(this, &FConsoleCommandPanelModule::PluginButtonClicked),
        FCanExecuteAction());

    UToolMenus::RegisterStartupCallback(FSimpleMulticastDelegate::FDelegate::CreateRaw(this, &FConsoleCommandPanelModule::RegisterMenus));

    FGlobalTabmanager::Get()->RegisterNomadTabSpawner(ConsoleCommandPanelTabName, FOnSpawnTab::CreateRaw(this, &FConsoleCommandPanelModule::OnSpawnPluginTab))
        .SetDisplayName(LOCTEXT("FConsoleCommandPanelTabTitle", "ConsoleCommandPanel"))
        .SetMenuType(ETabSpawnerMenuType::Hidden);

    FCoreDelegates::GetOnPostEngineInit().AddRaw(this, &FConsoleCommandPanelModule::LoadDefaultCommands);

    // Auto-start commands need an editor world, so they are run once a map has been opened
    // (OnMapOpened also covers editors that finish initializing without a startup map).
    FEditorDelegates::OnMapOpened.AddRaw(this, &FConsoleCommandPanelModule::OnEditorMapOpened);
    FEditorDelegates::OnEditorInitialized.AddRaw(this, &FConsoleCommandPanelModule::OnEditorInitialized);
}

void FConsoleCommandPanelModule::ShutdownModule()
{
    FCoreDelegates::GetOnPostEngineInit().RemoveAll(this);
    FEditorDelegates::OnMapOpened.RemoveAll(this);
    FEditorDelegates::OnEditorInitialized.RemoveAll(this);

    if (AutoRunTickerHandle.IsValid())
    {
        FTSTicker::RemoveTicker(AutoRunTickerHandle);
        AutoRunTickerHandle.Reset();
    }

    UToolMenus::UnRegisterStartupCallback(this);
    UToolMenus::UnregisterOwner(this);
    FConsoleCommandPanelStyle::Shutdown();
    FConsoleCommandPanelCommands::Unregister();
    FGlobalTabmanager::Get()->UnregisterNomadTabSpawner(ConsoleCommandPanelTabName);
}



TSharedRef<SDockTab> FConsoleCommandPanelModule::OnSpawnPluginTab(const FSpawnTabArgs& SpawnTabArgs)
{
    UConsoleCommandPanelSettings* Settings = UConsoleCommandPanelSettings::Get();

    TSharedPtr<TArray<TSharedPtr<FConsoleCommand>>> FullList = MakeShareable(new TArray<TSharedPtr<FConsoleCommand>>());
    TSharedPtr<TArray<TSharedPtr<FConsoleCommand>>> VisibleList = MakeShareable(new TArray<TSharedPtr<FConsoleCommand>>());
    for (const FConsoleCommand& Cmd : Settings->Commands)
    {
        FullList->Add(MakeShareable(new FConsoleCommand(Cmd)));
    }
    *VisibleList = *FullList;

    TSharedPtr<FString> CurrentCommandText = MakeShareable(new FString());
    TSharedPtr<FText> ActionButtonText = MakeShareable(new FText(FText::FromString(TEXT("Add"))));
    TSharedPtr<TSharedPtr<FConsoleCommand>> EditingItem = MakeShareable(new TSharedPtr<FConsoleCommand>());
    TSharedPtr<TSharedPtr<SListView<TSharedPtr<FConsoleCommand>>>> ListViewHolder =
        MakeShareable(new TSharedPtr<SListView<TSharedPtr<FConsoleCommand>>>());
    TSharedPtr<TSharedPtr<SButton>> ActionButtonHolder = MakeShareable(new TSharedPtr<SButton>());
    TSharedPtr<SEditableTextBox> SearchInput;

    // ===== Tooltip builder =====
    auto BuildTooltip = [](const FString& FullCommand) -> FString
        {
            if (FullCommand.IsEmpty()) return FString();

            FString CommandName = FullCommand;
            FString UserParams;

            // �Ȱ������ַ����飨��Щ����ע��ʱ�������Σ�
            IConsoleObject* Obj = IConsoleManager::Get().FindConsoleObject(*FullCommand);

            // �Ҳ����ٰ���һ���ո���
            if (!Obj)
            {
                int32 SpaceIdx;
                if (FullCommand.FindChar(TEXT(' '), SpaceIdx))
                {
                    CommandName = FullCommand.Left(SpaceIdx);
                    UserParams = FullCommand.Mid(SpaceIdx + 1).TrimStartAndEnd();
                    Obj = IConsoleManager::Get().FindConsoleObject(*CommandName);
                }
            }

            // ���Ҳ���������ʾ "(command not found)"��ֻ��ʾ�����
            // ��Ϊ stat��show��r. ��ϵ�������ע�᷽ʽ��һ���� IConsoleManager
            if (!Obj)
            {
                return FString::Printf(TEXT("[%s]"), *FullCommand);
            }

            FString Help = Obj->GetHelp();
            FString Description;
            FString ParamHelp;
            int32 BracketIdx = INDEX_NONE;
            for (int32 i = 0; i < Help.Len(); ++i)
            {
                if (Help[i] == TEXT('[') || Help[i] == TEXT('{')) { BracketIdx = i; break; }
            }
            if (BracketIdx == INDEX_NONE) Description = Help.TrimStartAndEnd();
            else if (BracketIdx == 0)     ParamHelp = Help.TrimStartAndEnd();
            else
            {
                Description = Help.Left(BracketIdx).TrimStartAndEnd();
                ParamHelp = Help.Mid(BracketIdx).TrimStartAndEnd();
            }

            FString Result = FString::Printf(TEXT("[%s | %s]"),
                *CommandName, UserParams.IsEmpty() ? TEXT("-") : *UserParams);
            if (!Description.IsEmpty()) Result += TEXT("\n") + Description;
            if (!ParamHelp.IsEmpty())   Result += TEXT("\n") + ParamHelp;
            return Result;
        };
    // ===== Command input factory =====
    auto MakeCommandInput = [CurrentCommandText]() -> TSharedRef<SWidget>
        {
            return SNew(SSuggestionTextBox)
                .Text(FText::FromString(*CurrentCommandText))
                .HintText(FText::FromString(TEXT("Console Command")))
                .ForegroundColor(FSlateColor(FLinearColor::White))
                .OnTextChanged_Lambda([CurrentCommandText](const FText& NewText)
                    {
                        *CurrentCommandText = NewText.ToString();
                    })
                .OnShowingSuggestions_Lambda([](const FString& Input, TArray<FString>& Out)
                    {
                        GetConsoleSuggestions(Input, Out);
                    });
        };

    // ===== Pre-build input widgets so lambdas capture valid pointers =====
    TSharedPtr<SEditableTextBox> DisplayNameInput = SNew(SEditableTextBox)
        .HintText(FText::FromString(TEXT("Display Name")));

    TSharedPtr<SBox> CommandInputBox = SNew(SBox)
        .ToolTipText_Lambda([CurrentCommandText, BuildTooltip]() -> FText
            {
                FString Cmd = CurrentCommandText->TrimStartAndEnd();
                if (Cmd.IsEmpty()) return FText::GetEmpty();
                return FText::FromString(BuildTooltip(Cmd));
            })
        [
            MakeCommandInput()
        ];

    // ===== Auto-start toggle helper =====
    auto SetAutoRun = [Settings](const TSharedPtr<FConsoleCommand>& Item, bool bNewValue)
        {
            if (!Item.IsValid()) return;

            Item->bAutoRun = bNewValue;

            for (FConsoleCommand& S : Settings->Commands)
            {
                if (S.DisplayName == Item->DisplayName && S.Command == Item->Command)
                {
                    S.bAutoRun = bNewValue;
                    break;
                }
            }

            Settings->SaveConfig();
        };

    // ===== Build ListView =====
    TSharedRef<SListView<TSharedPtr<FConsoleCommand>>> ListViewRef =
        SNew(SListView<TSharedPtr<FConsoleCommand>>)
        .ListItemsSource(VisibleList.Get())
        .OnGenerateRow_Lambda([=](TSharedPtr<FConsoleCommand> Item, const TSharedRef<STableViewBase>& OwnerTable)
            {
                if (!Item.IsValid())
                    return SNew(STableRow<TSharedPtr<FConsoleCommand>>, OwnerTable);

                TSharedPtr<FText> AutoRunLabel = MakeShareable(new FText(GetAutoRunButtonLabel(Item->bAutoRun)));
                TSharedPtr<TSharedPtr<SButton>> AutoRunButtonHolder = MakeShareable(new TSharedPtr<SButton>());

                return SNew(STableRow<TSharedPtr<FConsoleCommand>>, OwnerTable)
                    .ToolTipText_Lambda([Item, BuildTooltip]() -> FText
                        {
                            return FText::FromString(BuildTooltip(Item->Command));
                        })
                    [
                        SNew(SHorizontalBox)
                            + SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center).Padding(5)
                            [
                                SNew(STextBlock).Text(FText::FromString(Item->DisplayName))
                            ]
                            + SHorizontalBox::Slot().AutoWidth().Padding(2)
                            [
                                SAssignNew(*AutoRunButtonHolder, SButton)
                                    .Text_Lambda([AutoRunLabel]() -> FText { return *AutoRunLabel; })
                                    .ForegroundColor_Lambda([Item]() -> FSlateColor
                                        {
                                            return (Item.IsValid() && Item->bAutoRun)
                                                ? FSlateColor(FLinearColor(0.20f, 0.75f, 0.35f))
                                                : FSlateColor(FLinearColor(0.65f, 0.65f, 0.65f));
                                        })
                                    .ToolTipText_Lambda([Item]() -> FText
                                        {
                                            return FText::FromString(GetAutoRunToolTip(Item.IsValid() ? Item->bAutoRun : false));
                                        })
                                    .OnClicked_Lambda([=]()
                                        {
                                            const bool bNewValue = !Item.IsValid() || !Item->bAutoRun;
                                            SetAutoRun(Item, bNewValue);

                                            *AutoRunLabel = GetAutoRunButtonLabel(bNewValue);
                                            if (AutoRunButtonHolder->IsValid())
                                            {
                                                (*AutoRunButtonHolder)->Invalidate(EInvalidateWidgetReason::Layout);
                                            }
                                            return FReply::Handled();
                                        })
                            ]
                            + SHorizontalBox::Slot().AutoWidth().Padding(2)
                            [
                                SNew(SButton).Text(FText::FromString(TEXT("Run")))
                                    .OnClicked_Lambda([Item]()
                                        {
                                            if (GEditor) GEditor->Exec(GEditor->GetEditorWorldContext().World(), *Item->Command);
                                            return FReply::Handled();
                                        })
                            ]
                        + SHorizontalBox::Slot().AutoWidth().Padding(2)
                            [
                                SNew(SButton).Text(FText::FromString(TEXT("Edit")))
                                    .OnClicked_Lambda([=]()
                                        {
                                            *EditingItem = Item;
                                            *CurrentCommandText = Item->Command;

                                            DisplayNameInput->SetText(FText::FromString(Item->DisplayName));
                                            CommandInputBox->SetContent(MakeCommandInput());

                                            *ActionButtonText = FText::FromString(TEXT("Update"));
                                            if (ActionButtonHolder->IsValid())
                                            {
                                                (*ActionButtonHolder)->Invalidate(EInvalidateWidgetReason::Layout);
                                            }
                                            return FReply::Handled();
                                        })
                            ]
                        + SHorizontalBox::Slot().AutoWidth().Padding(2)
                            [
                                SNew(SButton).Text(FText::FromString(TEXT("Delete")))
                                    .OnClicked_Lambda([=]()
                                        {
                                            Settings->Commands.RemoveAll([Item](const FConsoleCommand& C)
                                                {
                                                    return C.DisplayName == Item->DisplayName && C.Command == Item->Command;
                                                });
                                            Settings->SaveConfig();

                                            FullList->RemoveSingle(Item);
                                            VisibleList->RemoveSingle(Item);

                                            if ((*EditingItem).IsValid() && (*EditingItem) == Item)
                                            {
                                                (*EditingItem).Reset();
                                            }

                                            if (ListViewHolder->IsValid()) (*ListViewHolder)->RequestListRefresh();
                                            return FReply::Handled();
                                        })
                            ]
                    ];
            });

    *ListViewHolder = ListViewRef;

    // ===== Tab =====
    TSharedRef<SDockTab> Tab = SNew(SDockTab)
        .TabRole(ETabRole::NomadTab)
        [
            SNew(SVerticalBox)

                // ===== Input area =====
                + SVerticalBox::Slot().AutoHeight().Padding(5)
                [
                    SNew(SHorizontalBox)
                        + SHorizontalBox::Slot().FillWidth(0.3f).Padding(2)
                        [
                            DisplayNameInput.ToSharedRef()
                        ]
                        + SHorizontalBox::Slot().FillWidth(0.7f).Padding(2)
                        [
                            CommandInputBox.ToSharedRef()
                        ]
                        + SHorizontalBox::Slot().AutoWidth().Padding(2)
                        [
                            SAssignNew(*ActionButtonHolder, SButton)
                                .Text_Lambda([ActionButtonText]() { return *ActionButtonText; })
                                .OnClicked_Lambda([=]()
                                    {
                                        FString Name = DisplayNameInput->GetText().ToString();
                                        FString Cmd = *CurrentCommandText;
                                        if (Name.IsEmpty() || Cmd.IsEmpty()) return FReply::Handled();

                                        if ((*EditingItem).IsValid())
                                        {
                                            TSharedPtr<FConsoleCommand> Old = *EditingItem;
                                            for (FConsoleCommand& S : Settings->Commands)
                                            {
                                                if (S.DisplayName == Old->DisplayName && S.Command == Old->Command)
                                                {
                                                    S.DisplayName = Name;
                                                    S.Command = Cmd;
                                                    break;
                                                }
                                            }
                                            Old->DisplayName = Name;
                                            Old->Command = Cmd;
                                            (*EditingItem).Reset();
                                        }
                                        else
                                        {
                                            FConsoleCommand NewCmd;
                                            NewCmd.DisplayName = Name;
                                            NewCmd.Command = Cmd;
                                            Settings->Commands.Add(NewCmd);

                                            TSharedPtr<FConsoleCommand> NewItem = MakeShareable(new FConsoleCommand(NewCmd));
                                            FullList->Add(NewItem);
                                            VisibleList->Add(NewItem);
                                        }

                                        Settings->SaveConfig();

                                        DisplayNameInput->SetText(FText::GetEmpty());
                                        *CurrentCommandText = TEXT("");
                                        CommandInputBox->SetContent(MakeCommandInput());

                                        *ActionButtonText = FText::FromString(TEXT("Add"));
                                        if (ActionButtonHolder->IsValid())
                                        {
                                            (*ActionButtonHolder)->Invalidate(EInvalidateWidgetReason::Layout);
                                        }

                                        if (ListViewHolder->IsValid()) (*ListViewHolder)->RequestListRefresh();
                                        return FReply::Handled();
                                    })
                        ]
                ]

            // ===== Search area =====
            + SVerticalBox::Slot().AutoHeight().Padding(5, 0, 5, 5)
                [
                    SAssignNew(SearchInput, SEditableTextBox)
                        .HintText(FText::FromString(TEXT("Search...")))
                        .OnTextChanged_Lambda([=](const FText& NewText)
                            {
                                FString Query = NewText.ToString().TrimStartAndEnd();
                                VisibleList->Empty();

                                if (Query.IsEmpty())
                                {
                                    *VisibleList = *FullList;
                                }
                                else
                                {
                                    for (const TSharedPtr<FConsoleCommand>& Item : *FullList)
                                    {
                                        if (!Item.IsValid()) continue;
                                        if (Item->DisplayName.Contains(Query, ESearchCase::IgnoreCase) ||
                                            Item->Command.Contains(Query, ESearchCase::IgnoreCase))
                                        {
                                            VisibleList->Add(Item);
                                        }
                                    }
                                }

                                if (ListViewHolder->IsValid()) (*ListViewHolder)->RequestListRefresh();
                            })
                ]

            // ===== List area =====
            + SVerticalBox::Slot().FillHeight(1.0f).Padding(5)
                [
                    ListViewRef
                ]
        ];

    return Tab;
}

void FConsoleCommandPanelModule::PluginButtonClicked()
{
    FGlobalTabmanager::Get()->TryInvokeTab(ConsoleCommandPanelTabName);
}

void FConsoleCommandPanelModule::RegisterMenus()
{
    FToolMenuOwnerScoped OwnerScoped(this);

    {
        UToolMenu* Menu = UToolMenus::Get()->ExtendMenu("LevelEditor.MainMenu.Window");
        {
            FToolMenuSection& Section = Menu->FindOrAddSection("WindowLayout");
            Section.AddMenuEntryWithCommandList(FConsoleCommandPanelCommands::Get().OpenPluginWindow, PluginCommands);
        }
    }

    {
        UToolMenu* ToolbarMenu = UToolMenus::Get()->ExtendMenu("LevelEditor.LevelEditorToolBar.PlayToolBar");
        {
            FToolMenuSection& Section = ToolbarMenu->FindOrAddSection("PluginTools");
            {
                FToolMenuEntry& Entry = Section.AddEntry(FToolMenuEntry::InitToolBarButton(FConsoleCommandPanelCommands::Get().OpenPluginWindow));
                Entry.SetCommandList(PluginCommands);
            }
        }
    }
}

#undef LOCTEXT_NAMESPACE

IMPLEMENT_MODULE(FConsoleCommandPanelModule, ConsoleCommandPanel)