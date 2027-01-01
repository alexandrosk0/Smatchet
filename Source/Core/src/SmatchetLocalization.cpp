#include "SmatchetLocalization.h"

#include "ConfigManager.h"
#include "Logger.h"
#include "SmatchetLocalizationFormatGuard.h"
#include "StringUtil.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {

struct TranslationEntry {
    const char* Key;
    const char* English;
    const char* French;
};

const TranslationEntry kEntries[] = {
    {"common.save", "Save", u8"Enregistrer"},
    {"common.save_sync", "Save & Sync", u8"Enregistrer et synchroniser"},
    {"common.cancel", "Cancel", u8"Annuler"},
    {"common.discard", "Discard", u8"Abandonner"},
    {"common.keep_editing", "Keep editing", u8"Continuer la saisie"},
    {"toolbar.editor.discard_title", "Discard changes?", u8"Abandonner les modifications ?"},
    {"toolbar.editor.discard_body", "Close the editor and drop the changes made to the toolbar?",
     u8"Fermer l'éditeur et abandonner les modifications de la barre d'outils ?"},
    {"common.close", "Close", u8"Fermer"},
    {"common.clear", "Clear", u8"Effacer"},
    {"common.apply", "Apply", u8"Appliquer"},
    {"common.refresh", "Refresh", u8"Actualiser"},
    {"common.reload", "Reload", u8"Recharger"},
    {"common.copy", "Copy", u8"Copier"},
    {"common.create", "Create", u8"Créer"},
    {"common.delete", "Delete", u8"Supprimer"},
    {"common.add", "Add", u8"Ajouter"},
    {"common.loading", "Loading...", u8"Chargement..."},
    {"common.loading_ellipsis", "(loading...)", u8"(chargement...)"},
    {"common.none", "(none)", u8"(aucun)"},
    {"common.unset", "(unset)", u8"(non défini)"},
    {"common.new", "new", u8"nouveau"},
    {"common.ok", "OK", u8"OK"},
    {"common.fail", "FAIL", u8"ÉCHEC"},
    {"common.no_changes", "no changes", u8"aucun changement"},
    {"common.not_in_cache", "not in cache", u8"absent du cache"},

    {"toast.tracker", "Tracker", u8"Suivi"},
    {"toast.active_project", "Active Project", u8"Projet actif"},
    {"toast.lua_action", "Lua Action", u8"Action Lua"},
    {"toast.comment_posted", "Comment Posted", u8"Commentaire publié"},
    {"toast.comment_failed", "Comment Failed", u8"Échec du commentaire"},
    {"toast.queued_offline", "Queued Offline", u8"Mis en file hors ligne"},
    {"toast.edits_kept_on_suspend", "Edits kept", u8"Modifications conservées"},
    {"toast.edits_kept_on_suspend_detail",
     "Edits not sent yet were saved on this device. They are sent from the offline queue.",
     u8"Les modifications non envoyées ont été enregistrées sur cet appareil. Elles sont envoyées depuis la file "
     u8"hors ligne."},

    // remove-global-project-key.md: badge for dead-letter rows whose draft
    // was missing a project after the legacy-project sweep.
    {"offlineQueue.badge.missingProject", "missing project", u8"projet manquant"},
    {"offlineQueue.badge.missingProject.tooltip",
     "This queued create was missing a project after the project-key migration. Restore and pick a project to retry.",
     u8"Cette création en file d'attente n'avait pas de projet après la migration de la clé de projet. "
     u8"Restaurez-la et choisissez un projet pour réessayer."},

    {"toast.success", "Success", u8"Succès"},
    {"toast.import_error", "Import Error", u8"Erreur d'import"},
    {"toast.sync_failed", "Sync Failed", u8"Échec de la synchronisation"},
    {"toast.sync_warning", "Sync Warning", u8"Avertissement de synchronisation"},
    {"toast.sync_complete", "Sync Complete", u8"Synchronisation terminée"},
    {"toast.syncing", "Syncing", u8"Synchronisation"},
    {"toast.field_update_saved", "Field update saved to Tracker.", u8"Mise à jour du champ enregistrée dans le suivi."},
    {"toast.refreshing_issues", "Refreshing issues from Tracker...", u8"Actualisation des tickets depuis le suivi..."},
    {"toast.failed_jira_comment", "Failed to post Jira comment.", u8"Impossible de publier le commentaire Jira."},
    {"toast.tracker_reachable_required",
     "Grid edits and quick comment actions stay disabled until Tracker is reachable.",
     u8"Les modifications de grille et les commentaires rapides restent désactivés tant que le suivi n'est pas "
     u8"joignable."},

    {"menu.settings", "Settings", u8"Paramètres"},
    {"menu.workspace", "Workspace", u8"Espace de travail"},
    {"menu.grid", "Grid", u8"Grille"},
    {"menu.views_queries", "Views & Queries...", u8"Vues et requêtes..."},
    {"menu.reset_workspace_layout", "Reset Workspace Layout", u8"Réinitialiser la disposition"},
    {"menu.selection", "Selection", u8"Sélection"},
    {"menu.select_all", "Select All", u8"Tout sélectionner"},
    {"menu.clear_selection", "Clear Selection", u8"Effacer la sélection"},
    {"menu.undo", "Undo", u8"Annuler"},
    {"menu.keyboard_shortcuts", "Keyboard Shortcuts...", u8"Raccourcis clavier..."},
    {"menu.redo", "Redo", u8"Rétablir"},
    {"menu.cut", "Cut", u8"Couper"},
    {"menu.exit", "Exit", u8"Quitter"},
    {"menu.tools", "Tools", u8"Outils"},
    {"menu.issues", "Issues", u8"Tickets"},
    {"menu.import_issues", "Import Issues...", u8"Importer des tickets..."},
    {"menu.export_issues", "Export Issues...", u8"Exporter des tickets..."},
    {"menu.automation", "Automation", u8"Automatisation"},
    {"menu.scripts_actions", "Scripts & Actions...", u8"Scripts et actions..."},
    {"menu.agent_bridge_mcp", "Agent Bridge (MCP)...", u8"Passerelle agent (MCP)..."},
    {"menu.inspect", "Inspect", u8"Inspection"},
    {"menu.source_annotate", "Annotate...", u8"Annoter..."},
    {"menu.sync_audit", "Sync Audit...", u8"Audit de synchronisation..."},
    {"menu.runtime_log", "Runtime Log", u8"Journal d'exécution"},
    {"menu.performance_monitor", "Performance Monitor...", u8"Moniteur de performances..."},
    {"menu.read_only_mode", "Read-Only Mode", u8"Mode lecture seule"},
    {"menu.preferences", "Preferences...", u8"Préférences..."},
    {"menu.performance", "Performance...", u8"Performances..."},
    // Top-level menu. "View" is also the Assistant's active-view context checkbox, which means
    // something else in French, so that label resolves by its own key below (first entry wins
    // the English reverse lookup).
    {"menu.view", "View", u8"Affichage"},
    {"ai.context_block.view", "View", u8"Vue"},
    {"menu.windows", "Windows", u8"Fenêtres"},
    {"menu.open_views", "Open Views...", u8"Ouvrir les vues..."},
    {"menu.annotate_analysis", "Annotate...", u8"Annoter..."},
    {"menu.show_log", "Show Log", u8"Afficher le journal"},
    {"menu.backend_audit", "Backend audit...", u8"Audit du backend..."},
    {"menu.scripting", "Scripting...", u8"Scripts..."},
    {"menu.mcp_server", "MCP Server...", u8"Serveur MCP..."},
    {"menu.bulk", "Bulk", u8"Lot"},
    {"menu.bulk_import", "Bulk import...", u8"Import en lot..."},
    {"menu.bulk_export", "Bulk export...", u8"Export en lot..."},
    {"menu.about", "About Smatchet...", u8"À propos de Smatchet..."},

    // About modal (docs/plans/shipped/about-dialog-help-menu.md). Section headers and
    // buttons only — the DATA values (sha, compiler, paths, dep names) deliberately
    // bypass the dictionary so they stay copy-pasteable verbatim.
    {"about.section.build", "Build", u8"Build"},
    {"about.section.source", "Source", u8"Source"},
    {"about.section.runtime", "Runtime", u8"Exécution"},
    {"about.section.third_party", "Third-party", u8"Composants tiers"},
    {"about.open_github", "Open on GitHub", u8"Ouvrir sur GitHub"},
    {"about.link_open", "Open in Browser", u8"Ouvrir dans le navigateur"},
    {"about.link_copy", "Copy Link", u8"Copier le lien"},
    {"about.hint", "Select any value to copy it. Right-click a link for actions.",
     u8"Sélectionnez une valeur pour la copier. Clic droit sur un lien pour les actions."},
    // Placeholder shown in place of a missing value. Chrome, not data — the values
    // themselves stay verbatim per the comment above.
    {"about.unknown", "unknown", u8"inconnu"},

    {"window.about", "About Smatchet", u8"À propos de Smatchet"},
    {"window.preferences", "Preferences", u8"Préférences"},
    {"window.views", "Views", u8"Vues"},
    {"window.views_backend", "Views - %s", u8"Vues - %s"},
    {"views.jira_domain", "Domain", u8"Domaine"},
    {"views.jira_domain.help", "Which Jira site this view talks to. Extra sites are added in Preferences → Tracker.",
     u8"Site Jira auquel cette vue s'adresse. Les sites supplémentaires s'ajoutent dans Préférences → Suivi."},
    {"window.active_project", "Smatchet - Active Project", u8"Smatchet - Projet actif"},
    {"window.bulk_import", "Bulk Import Issues", u8"Importer des tickets en lot"},
    {"window.bulk_export", "Bulk export tickets", u8"Exporter des tickets en lot"},
    {"window.backend_audit", "Backend Audit", u8"Audit du backend"},
    {"window.attachment_preview", "Attachment Preview", u8"Aperçu des pièces jointes"},
    {"window.log", "Log", u8"Journal"},
    {"window.watchers", "Watchers", u8"Observateurs"},
    {"window.votes", "Votes", u8"Votes"},
    {"window.mcp_server", "MCP Server", u8"Serveur MCP"},
    {"window.expand.tooltip", "Expand over the whole workspace", u8"Agrandir sur tout l'espace de travail"},
    {"window.minimize.tooltip", "Minimize (restore previous position)", u8"Réduire (restaurer la position précédente)"},

    // Preferences navigation rail + section headers. These mirror the TitleEn strings in
    // PreferencesSchema.cpp verbatim: the rail and PrefsSection render them through the
    // SmatchetLocalizedImGui wrappers, which resolve by English reverse lookup, so the
    // English column here IS the lookup key. Titles whose English text already appears
    // elsewhere in this table (Tracker, Updates, Storage, Local database) are
    // intentionally absent — those existing rows already carry the right translation,
    // and duplicating them here would just add a redundant reverse-lookup entry. Appearance and Annotate have no such
    // earlier exact-match row (menu.* only has "Annotate..." with an ellipsis), so
    // they need their own entries here.
    {"prefs.cat.general", "General", u8"Général"},
    {"prefs.cat.appearance", "Appearance", u8"Apparence"},
    {"prefs.cat.annotate", "Annotate", u8"Annoter"},
    {"prefs.cat.connections", "Connections", u8"Connexions"},
    {"prefs.cat.ai_voice", "AI & Voice", u8"IA et voix"},
    {"prefs.cat.editing", "Editing", u8"Édition"},
    {"prefs.cat.shortcuts", "Shortcuts", u8"Raccourcis"},

    {"prefs.section.language_region", "Language & region", u8"Langue et région"},
    {"prefs.section.theme_font", "Theme & font", u8"Thème et police"},
    {"prefs.section.layout_density", "Layout & density", u8"Disposition et densité"},
    {"prefs.section.display", "Display", u8"Affichage"},
    {"prefs.section.backend_credentials", "Backend & credentials", u8"Backend et identifiants"},
    {"prefs.section.recent_projects", "Recent projects", u8"Projets récents"},
    {"prefs.section.change_notifications", "Change notifications", u8"Notifications de changement"},
    {"prefs.section.mcp", "MCP server", u8"Serveur MCP"},
    {"prefs.section.perforce", "Perforce", u8"Perforce"},
    {"prefs.section.activity", "Activity sources", u8"Sources d'activité"},
    {"prefs.section.assistant", "Assistant", u8"Assistant"},
    {"prefs.section.agent_context", "Agent context", u8"Contexte de l'agent"},
    {"prefs.section.dictation", "Voice dictation", u8"Dictée vocale"},
    {"prefs.section.voice_diagnostics", "Voice diagnostics", u8"Diagnostics vocaux"},
    {"prefs.section.grid", "Grid behaviour", u8"Comportement de la grille"},
    {"prefs.section.time_estimates", "Time estimates", u8"Estimations de temps"},
    {"prefs.section.work_log_templates", "Work log templates", u8"Modèles de journal de travail"},
    {"prefs.section.quick_comments", "Quick comments", u8"Commentaires rapides"},
    {"prefs.section.annotate_comments", "Annotate comments", u8"Commentaires d'annotation"},
    {"prefs.section.quick_create", "Unreal quick create", u8"Création rapide Unreal"},
    {"prefs.section.keyboard", "Keyboard shortcuts", u8"Raccourcis clavier"},
    {"prefs.section.system_shortcuts", "System shortcuts", u8"Raccourcis système"},
    {"prefs.section.analysis", "Analysis", u8"Analyse"},
    {"prefs.section.field_mapping", "Tracker field mapping", u8"Correspondance des champs"},
    {"prefs.section.colors", "Colors", u8"Couleurs"},

    // Preferences "Keyboard Shortcuts" tab + the shared capture widget + quick-bind popup.
    // See SmatchetPreferencesUi_Keybindings.cpp / SmatchetHotkeyCapture.cpp and
    // docs/plans/shipped/keyboard-shortcuts-rebindable.md.
    {"keybindings.editor.intro",
     "Rebind in-app keyboard shortcuts. Click a shortcut to capture a new key combo (Esc cancels). "
     "Changes save automatically.",
     u8"Réattribuez les raccourcis clavier de l'application. Cliquez sur un raccourci pour capturer une "
     u8"nouvelle combinaison de touches (Échap annule). Les changements sont enregistrés automatiquement."},
    {"keybindings.editor.searchHint", "Filter shortcuts...", u8"Filtrer les raccourcis..."},
    {"keybindings.editor.colCommand", "Action", u8"Action"},
    {"keybindings.editor.colShortcut", "Shortcut", u8"Raccourci"},
    {"keybindings.editor.colActions", "", ""},
    {"keybindings.editor.conflict", "conflicts with", u8"en conflit avec"},
    {"keybindings.editor.enabled", "On", u8"Activé"},
    {"keybindings.editor.clear", "Clear", u8"Effacer"},
    {"keybindings.editor.clearTooltip", "Remove every combo for this action",
     u8"Supprimer toutes les combinaisons de cette action"},
    {"keybindings.editor.addCombo", "+ Add", u8"+ Ajouter"},
    {"keybindings.editor.removeCombo", "Remove this combo", u8"Supprimer cette combinaison"},
    {"keybindings.editor.resetDefaults", "Reset all to defaults", u8"Tout réinitialiser par défaut"},
    {"keybindings.editor.addCommand", "Add shortcut for a command...", u8"Ajouter un raccourci pour une commande..."},
    {"keybindings.editor.addSearchHint", "Search commands...", u8"Rechercher des commandes..."},
    {"keybindings.editor.addNoneLeft", "All commands already have a shortcut row.",
     u8"Toutes les commandes ont déjà une ligne de raccourci."},
    {"keybindings.editor.systemHeader", "System shortcuts (not rebindable)", u8"Raccourcis système (non modifiables)"},
    {"keybindings.editor.unbound", "(unbound)", u8"(non défini)"},
    {"keybindings.editor.rebindButton", "Click to rebind", u8"Cliquer pour modifier"},
    {"keybindings.editor.capturing", "Press a key combo... (Esc to cancel)",
     u8"Appuyez sur une combinaison... (Échap pour annuler)"},
    {"keybindings.quickbind.title", "Set shortcut", u8"Définir le raccourci"},
    {"keybindings.quickbind.forCommand", "Shortcut for:", u8"Raccourci pour :"},
    {"keybindings.quickbind.conflict", "Already bound to:", u8"Déjà attribué à :"},
    {"keybindings.quickbind.replace", "Replace", u8"Remplacer"},
    {"keybindings.quickbind.replace_tip", "Take this combo off the other action and set it here.",
     u8"Retirer ce raccourci de l'autre action et l'attribuer ici."},
    {"keybindings.quickbind.replacesAll",
     "Set replaces every combo, currently:", u8"« Définir » remplace toutes les combinaisons, actuellement :"},
    {"keybindings.quickbind.set", "Set", u8"Définir"},
    {"keybindings.quickbind.clear", "Clear", u8"Effacer"},
    {"keybindings.quickbind.cancel", "Cancel", u8"Annuler"},
    {"prefs.local_data.help",
     "Stored tickets, offline create queues, and pending field edits live in a local SQLite file. "
     "Recreating it clears that data only; tracker credentials and views are not removed. A full "
     "issue refresh runs afterward.",
     u8"Les tickets en cache, les files de création hors ligne et les modifications de champs en "
     u8"attente sont stockés dans un fichier SQLite local. Le recréer efface uniquement ces données "
     u8"— pas les identifiants du suivi ni les vues. Une actualisation complète des tickets suit."},
    {"prefs.local_data.file_label", "Cache file:", u8"Fichier de cache :"},
    {"prefs.local_data.recreate", "Recreate database...", u8"Recréer la base..."},
    {"prefs.local_data.recreate_tooltip",
     "Permanently delete the local cache file, with the saved assistant conversation, and downloaded attachment "
     "copies and icons, and start with an empty database.",
     u8"Supprime définitivement le fichier de cache local, avec la conversation enregistrée de l'assistant, les "
     u8"pièces jointes et icônes téléchargées, et repart d'une base vide."},
    {"prefs.local_data.confirm_title", "Delete local database?", u8"Supprimer la base locale ?"},
    {"prefs.local_data.confirm_body",
     "This removes cached issues, downloaded attachment copies and icons, any queued offline writes, and the "
     "saved assistant conversation, pinned messages included, stored on this machine. It does not delete anything "
     "on the tracker. Continue?",
     u8"Cela supprime les tickets mis en cache, les pièces jointes et icônes téléchargées, les écritures hors "
     u8"ligne en file et la conversation enregistrée de l'assistant, messages épinglés compris, sur cet "
     u8"ordinateur. Rien n'est supprimé sur le suivi. Continuer ?"},
    {"prefs.local_data.confirm_go", "Delete and recreate", u8"Supprimer et recréer"},
    {"toast.local_db_recreated", "Local database recreated; refreshing issues.",
     u8"Base locale recréée ; actualisation des tickets."},
    {"toast.local_db_error_title", "Local database", u8"Base locale"},
    {"toast.local_db_recreate_failed_detail", "Could not recreate the local database.",
     u8"Impossible de recréer la base locale."},
    {"prefs.backend_selection", "Backend Selection", u8"Sélection du backend"},
    {"prefs.read_only_mode", "Read-only mode", u8"Mode lecture seule"},
    {"prefs.tracker_backend", "Tracker Backend", u8"Backend de suivi"},
    {"prefs.jira_config", "Jira Configuration (Atlassian Cloud)", u8"Configuration Jira (Atlassian Cloud)"},
    {"prefs.plane_config", "Plane Configuration (plane.so)", u8"Configuration Plane (plane.so)"},
    {"prefs.domain", "Domain", u8"Domaine"},
    {"prefs.email", "Email", u8"E-mail"},
    {"prefs.api_token", "API Token", u8"Jeton d'API"},
    {"prefs.url", "URL", u8"URL"},
    {"prefs.workspace_slug", "Workspace Slug", u8"Slug de l'espace de travail"},
    // "Recently used projects" section in Preferences (replaces the deleted rows).
    {"prefs.recentProjects", "Recently used projects", u8"Projets récemment utilisés"},
    {"prefs.recentProjects.forget", "Forget", u8"Oublier"},
    {"prefs.recentProjects.empty", "(none yet)", u8"(aucun pour l'instant)"},
    {"prefs.api_key", "API Key", u8"Clé d'API"},
    {"prefs.new_issue_inherit_jira", "New issue: inherit fields from last row (Jira)",
     u8"Nouveau ticket : hériter des champs de la dernière ligne (Jira)"},
    {"prefs.new_issue_inherit_plane", "New issue: inherit fields from last row (Plane)",
     u8"Nouveau ticket : hériter des champs de la dernière ligne (Plane)"},
    {"prefs.views_note", "Query/JQL and column fields are configured in the Views dashboard.",
     u8"La requête/JQL et les colonnes se configurent dans le tableau de bord des vues."},
    {"prefs.open_views_dashboard", "Open Views Dashboard", u8"Ouvrir le tableau des vues"},
    {"prefs.model", "Model", u8"Modèle"},
    {"prefs.base_url", "Base URL", u8"URL de base"},
    {"prefs.mcp_header", "MCP (Model Context Protocol)", u8"MCP (Model Context Protocol)"},
    {"prefs.enable_mcp", "Enable MCP server", u8"Activer le serveur MCP"},
    {"prefs.mcp_port", "MCP Port", u8"Port MCP"},
    {"prefs.mcp_bind_lan", "Bind on all interfaces (LAN)", u8"Écouter sur toutes les interfaces (LAN)"},
    {"prefs.mcp_auth_token", "MCP auth token (optional)", u8"Jeton d'authentification MCP (facultatif)"},
    {"prefs.mcp_allow_lua", "Allow MCP run_lua tool (dangerous)", u8"Autoriser l'outil MCP run_lua (dangereux)"},
    {"prefs.mcp_saved", "MCP settings saved to disk.", u8"Paramètres MCP enregistrés sur le disque."},
    {"prefs.typography", "Application Typography", u8"Typographie de l'application"},
    {"prefs.font", "Application Font", u8"Police de l'application"},
    {"prefs.language", "Language", u8"Langue"},
    {"language.en_us", "English", u8"Anglais"},
    {"language.fr_fr", "French", u8"Français"},
    {"language.fr_native", "Français", u8"Français"},
    {"prefs.grid_text", "Grid and field text", u8"Grille et texte des champs"},
    {"prefs.field_overflow_tooltips", "Show tooltips when text overflows",
     u8"Afficher une infobulle quand le texte déborde"},
    {"prefs.wheel_ticks", "Wheel ticks before horizontal scroll", u8"Crans de molette avant le défilement horizontal"},
    {"prefs.date_formatting", "Date Formatting", u8"Format des dates"},
    {"prefs.date_format_style", "Date Format Style", u8"Style de format de date"},
    {"prefs.date_relative_compact", "Relative / Compact", u8"Relatif / compact"},
    {"prefs.date_always_relative", "Always Relative", u8"Toujours relatif"},
    {"prefs.date_absolute_iso", "Absolute ISO", u8"ISO absolu"},
    {"prefs.date_absolute_friendly", "Absolute Friendly", u8"Absolu lisible"},
    {"prefs.compact_threshold", "Compact Relative Threshold (Days)", u8"Seuil relatif compact (jours)"},
    {"prefs.duration_suggestions", "Duration Suggestions", u8"Suggestions de durée"},
    {"prefs.bare_duration", "A number without a unit means", u8"Un nombre sans unité signifie"},
    {"prefs.bare_duration.minutes", "Minutes", u8"Minutes"},
    {"prefs.bare_duration.hours", "Hours", u8"Heures"},
    {"prefs.bare_duration.tooltip",
     "How a time typed or pasted without a unit is read. With Minutes, 90 is 1h 30m; with Hours, 2 is 2h. A time "
     "with a unit, like 45m, is not affected.",
     u8"Comment lire une durée saisie ou collée sans unité. Avec Minutes, 90 vaut 1h 30m ; avec Heures, 2 vaut 2h. Une "
     u8"durée avec une unité, comme 45m, n'est pas concernée."},
    {"assistant.swap.no_primary",
     "This layout has no primary side bar for the panel to move into. Windows > Reset Layout adds one.",
     u8"Cette disposition n'a pas de barre latérale principale où déplacer le panneau. Fenêtres > Reset Layout en "
     u8"ajoute une."},
    {"assistant.swap.no_secondary",
     "This layout has no secondary side bar for the panel to move into. Windows > Reset Layout adds one.",
     u8"Cette disposition n'a pas de barre latérale secondaire où déplacer le panneau. Fenêtres > Reset Layout en "
     u8"ajoute une."},
    {"prefs.time_estimates", "Time Estimates", u8"Estimations de temps"},
    {"prefs.work_log_templates", "Work Log Templates", u8"Modèles de journal de travail"},
    {"prefs.quick_comments", "Quick Comments", u8"Commentaires rapides"},
    {"prefs.annotate_comments", "Annotate Comments", u8"Commentaires d’annotation"},
    {"prefs.current_suggestions", "Current Suggestions:", u8"Suggestions actuelles :"},
    {"prefs.add_option", "Add Option", u8"Ajouter une option"},
    {"prefs.add_template", "Add Template", u8"Ajouter un modèle"},
    {"prefs.add_new_template", "+ Add New Template", u8"+ Ajouter un modèle"},
    {"prefs.edit_template", "Edit Selected Template details:", u8"Modifier les détails du modèle sélectionné :"},
    {"prefs.select_template", "Select a template above to view or edit its details.",
     u8"Sélectionnez un modèle ci-dessus pour l'afficher ou le modifier."},
    {"prefs.title", "Title:", u8"Titre :"},
    {"prefs.id", "ID:", u8"ID :"},
    {"prefs.body", "Body:", u8"Corps :"},

    // Assistant custom-endpoint consent modal (short visible line + (?) help body).
    {"prefs.assistant.endpoint_consent.short",
     "A custom endpoint can receive your %s API key - possibly in cleartext. Enable only if you trust it.",
     u8"Un point d'accès personnalisé peut recevoir votre clé d'API %s — parfois en clair. "
     u8"N'activez que si vous lui faites confiance."},
    {"prefs.assistant.endpoint_consent.help",
     "By default Smatchet sends your %s API key only to %s over HTTPS. Enabling custom "
     "endpoints lets a proxy / gateway host (Azure OpenAI, LiteLLM, openrouter) receive "
     "that key, and permits plain http:// to non-loopback hosts - sending the key in "
     "cleartext. Enable only if you trust the endpoint you configure.",
     u8"Par défaut, Smatchet n'envoie votre clé d'API %s qu'à %s via HTTPS. Autoriser un point "
     u8"d'accès personnalisé permet à un hôte proxy / passerelle (Azure OpenAI, LiteLLM, "
     u8"openrouter) de recevoir cette clé, et autorise le http:// en clair vers des hôtes non "
     u8"locaux — la clé transite alors en clair. N'activez que si vous faites confiance au point "
     u8"d'accès configuré."},
    {"prefs.assistant.allow_remote_server", "Allow a server on another machine",
     u8"Autoriser un serveur sur une autre machine"},
    {"prefs.assistant.remote_server_consent.short",
     "The server receives your messages and the ticket text sent with them, possibly in cleartext. Enable only if "
     "you trust it.",
     u8"Le serveur reçoit vos messages et le texte des tickets qui les accompagne, parfois en clair. N'activez que si "
     u8"vous lui faites confiance."},
    {"prefs.assistant.remote_server_consent.help",
     "By default Smatchet talks to a local AI provider only on this machine. With this on, it uses the server in the "
     "base URL wherever it is, also over plain http://. Private network addresses such as 192.168.1.5 are refused "
     "either way: use the server's name.",
     u8"Par défaut, Smatchet ne contacte un fournisseur d'IA local que sur cette machine. Si cette option est activée, "
     u8"il utilise le serveur de l'URL de base où qu'il soit, y compris en http:// non chiffré. Les adresses de réseau "
     u8"privé comme 192.168.1.5 restent refusées : utilisez le nom du serveur."},

    // Assistant tab — shortened tooltips + (?) help bodies.
    {"prefs.assistant.reasoning_effort.short", "OpenAI `reasoning_effort` request parameter.",
     u8"Paramètre de requête OpenAI « reasoning_effort »."},
    {"prefs.assistant.reasoning_effort.help",
     "How long a reasoning model thinks (OpenAI `reasoning_effort`). Sent to OpenAI "
     "reasoning models (o-series, GPT-5 and later), DeepSeek and local "
     "OpenAI-compatible servers. Not sent to other OpenAI models, Anthropic or "
     "native Ollama.",
     u8"Durée de réflexion d'un modèle de raisonnement (« reasoning_effort » d'OpenAI). Envoyé "
     u8"aux modèles de raisonnement d'OpenAI (série o, GPT-5 et suivants), à DeepSeek et aux "
     u8"serveurs locaux compatibles OpenAI. Pas aux autres modèles OpenAI, à Anthropic ni à Ollama natif."},
    {"prefs.assistant.agents_md.help",
     "Layered system prompt injected into every Assistant turn. Global layer "
     "defaults to %LOCALAPPDATA%/Smatchet/agents.md when blank. Each layer "
     "capped at 64 KB.",
     u8"Invite système en couches injectée à chaque tour de l'Assistant. La couche globale "
     u8"vaut %LOCALAPPDATA%/Smatchet/agents.md si vide. Chaque couche est limitée à 64 Ko."},
    {"prefs.assistant.agents_md_global.short", "Override the global agents.md location.",
     u8"Remplace l'emplacement global d'agents.md."},
    {"prefs.assistant.agents_md_global.help",
     "Default %LOCALAPPDATA%/Smatchet/agents.md when blank. Override to point "
     "at a checked-in shared file.",
     u8"Par défaut %LOCALAPPDATA%/Smatchet/agents.md si vide. Remplacez pour pointer vers un "
     u8"fichier partagé versionné."},
    {"prefs.assistant.agents_md_project.short", "Explicit project-layer path.",
     u8"Chemin explicite de la couche projet."},
    {"prefs.assistant.agents_md_project.help",
     "When set, this exact path is used as the project layer. Leave blank to "
     "disable the project layer entirely unless Auto-discover is enabled below.",
     u8"Si renseigné, ce chemin exact sert de couche projet. Laissez vide pour désactiver la "
     u8"couche projet, sauf si la découverte automatique est activée ci-dessous."},
    {"prefs.assistant.agents_md_autodiscover.short", "Walk up from cwd looking for agents.md.",
     u8"Remonte depuis le répertoire courant à la recherche d'agents.md."},
    {"prefs.assistant.agents_md_autodiscover.help",
     "OFF (default): only the Global file + explicit Project path are used. ON: "
     "walks up the cwd chain looking for agents.md / AGENTS.md.",
     u8"OFF (défaut) : seuls le fichier global et le chemin projet explicite sont utilisés. "
     u8"ON : remonte la chaîne de répertoires à la recherche d'agents.md / AGENTS.md."},
    {"prefs.assistant.saved_title", "Assistant settings", u8"Paramètres de l'assistant"},
    {"prefs.assistant.saved_body", "Settings saved.", u8"Paramètres enregistrés."},
    {"prefs.assistant.unsaved", "Unsaved changes", u8"Modifications non enregistrées"},
    {"prefs.assistant.no_changes", "No unsaved changes", u8"Aucune modification non enregistrée"},

    // Whisper tab — shortened PTT intro + (?) help body.
    {"prefs.whisper.ptt.short", "Push-to-talk dictation: hold the hotkey, speak, release.",
     u8"Dictée en appui-pour-parler : maintenez le raccourci, parlez, relâchez."},
    {"prefs.whisper.ptt.help",
     "Push-to-talk dictation. Hold the configured hotkey, speak, release. "
     "Transcription runs locally when a Whisper model is on disk; falls back "
     "to OpenAI Whisper API when no model is present (cloud mode requires an "
     "API key).",
     u8"Dictée en appui-pour-parler. Maintenez le raccourci configuré, parlez, relâchez. La "
     u8"transcription s'exécute localement quand un modèle Whisper est sur disque ; bascule "
     u8"vers l'API OpenAI Whisper sinon (le mode cloud exige une clé d'API)."},

    // Local-data tab — shortened intro/storage text + (?) help bodies.
    {"prefs.local_data.recreate_intro.short", "Local SQLite cache: tickets, offline queues, pending edits.",
     u8"Cache SQLite local : tickets, files hors-ligne, modifications en attente."},
    {"prefs.local_data.recreate_intro.help",
     "Stored tickets, offline create queues, pending field edits, and the assistant conversation live in a "
     "local SQLite file. Recreating it clears that data and the downloaded attachment copies "
     "and icons; tracker credentials and views are not removed. A full issue refresh runs afterward.",
     u8"Les tickets stockés, les files de création hors-ligne, les modifications de champs en "
     u8"attente et la conversation de l'assistant vivent dans un fichier SQLite local. Le recréer efface ces données "
     u8"ainsi que les "
     u8"pièces jointes et icônes téléchargées ; les identifiants du tracker et les vues sont "
     u8"conservés. Un rafraîchissement complet des tickets s'exécute ensuite."},
    {"prefs.local_data.storage_unreal.help",
     "Plugin default: writable files (config / views / SQLite cache / ImGui "
     "layout) live in <UnrealProject>/Saved next to the runtime cache. Switch to "
     "Shared when the project dir is read-only (source-controlled, network share, "
     "sandboxed runner) and Smatchet should instead use your OS user-data folder. "
     "Change takes effect on next launch.",
     u8"Défaut plugin : les fichiers inscriptibles (config / vues / cache SQLite / disposition "
     u8"ImGui) vivent dans <ProjetUnreal>/Saved à côté du cache d'exécution. Passez à Partagé "
     u8"quand le dossier projet est en lecture seule (géré en version, partage réseau, exécuteur "
     u8"sandboxé) et que Smatchet doit utiliser le dossier utilisateur de l'OS. Prend effet au "
     u8"prochain lancement."},
    {"prefs.local_data.storage_standalone.help",
     "Standalone default: writable files live in your OS user-data folder, shared "
     "across exes / installs. Switch to Portable to keep all writable files next "
     "to the executable instead — useful when running from a thumb drive or "
     "testing parallel builds. Change takes effect on next launch.",
     u8"Défaut autonome : les fichiers inscriptibles vivent dans le dossier utilisateur de "
     u8"l'OS, partagé entre exécutables / installations. Passez à Portable pour garder tous les "
     u8"fichiers inscriptibles à côté de l'exécutable — utile depuis une clé USB ou pour tester "
     u8"des builds parallèles. Prend effet au prochain lancement."},

    // Appearance tab — shortened tooltips + (?) help bodies.
    {"prefs.appearance.font.short", "Application-wide font; applies instantly.",
     u8"Police de toute l'application ; appliquée instantanément."},
    {"prefs.appearance.font.help",
     "Select the typography for the entire application. Rebuilds and reloads the "
     "font atlas instantly.",
     u8"Choisit la typographie de toute l'application. Reconstruit et recharge l'atlas de "
     u8"polices instantanément."},
    {"prefs.appearance.language.short", "UI language; applies immediately.",
     u8"Langue de l'interface ; appliquée immédiatement."},
    {"prefs.appearance.language.help",
     "Select the UI language. App-owned UI text changes immediately; tracker data "
     "is shown as-is.",
     u8"Choisit la langue de l'interface. Le texte de l'application change immédiatement ; les "
     u8"données du tracker sont affichées telles quelles."},
    {"prefs.appearance.overflow_tooltips.short", "Hover truncated cells to read the full text.",
     u8"Survolez les cellules tronquées pour lire le texte complet."},
    {"prefs.appearance.overflow_tooltips.help",
     "When a value is truncated to fit the cell, or spans multiple lines, hover "
     "to read the full text in a tooltip.",
     u8"Quand une valeur est tronquée pour tenir dans la cellule, ou s'étend sur plusieurs "
     u8"lignes, survolez pour lire le texte complet dans une infobulle."},
    {"prefs.appearance.wheel_swallow.short", "Wheel ticks swallowed at the grid edge.",
     u8"Crans de molette absorbés au bord de la grille."},
    {"prefs.appearance.wheel_swallow.help",
     "At top/bottom of the ticket grid, vertical wheel starts horizontal "
     "scrolling after this many wheel ticks. 0 routes immediately.",
     u8"En haut/bas de la grille de tickets, la molette verticale déclenche le défilement "
     u8"horizontal après ce nombre de crans. 0 bascule immédiatement."},
    {"prefs.appearance.date_format.short", "How date values render across the UI.",
     u8"Rendu des dates dans toute l'interface."},
    {"prefs.appearance.date_format.help",
     "Select the how date and datetime values are rendered in the grids and UI "
     "panels.",
     u8"Choisit comment les valeurs de date et d'heure sont rendues dans les grilles et les "
     u8"panneaux de l'interface."},
    {"prefs.appearance.date_threshold.short", "Days before compact dates switch to absolute.",
     u8"Jours avant le passage des dates compactes en absolu."},
    {"prefs.appearance.date_threshold.help",
     "Threshold in days where the compact view transitions from relative "
     "(e.g. -3d) to short absolute (e.g. May 07 '26).",
     u8"Seuil en jours où la vue compacte passe du relatif (ex. -3j) à l'absolu court "
     u8"(ex. 07 mai 26)."},
    {"prefs.appearance.vsync.short", "Sync rendering with the monitor refresh rate.",
     u8"Synchronise le rendu avec le taux de rafraîchissement de l'écran."},
    {"prefs.appearance.cjk.help",
     "Draws these characters with the fonts of Windows instead of boxes. Applies at once and "
     "takes about 50 MB of memory while it is on.",
     u8"Affiche ces caractères avec les polices de Windows au lieu de carrés. S'applique tout de suite et "
     u8"utilise environ 50 Mo de mémoire tant que l'option est active."},
    {"prefs.appearance.vsync.help",
     "Synchronize rendering with the monitor refresh rate. Disabling uncaps the "
     "frame rate (higher CPU/GPU usage).",
     u8"Synchronise le rendu avec le taux de rafraîchissement de l'écran. Désactiver libère la "
     u8"cadence d'images (usage CPU/GPU plus élevé)."},

    // Tracker tab — shortened tooltips + (?) help bodies.
    {"prefs.tracker.read_only.short", "Disables all tracker-changing actions. Saves as soon as you change it.",
     u8"Désactive toute action modifiant le tracker. Enregistré dès que vous le changez."},
    {"prefs.tracker.read_only.autosaved", "Saved automatically, no Save & Sync needed.",
     u8"Enregistré automatiquement, sans Enregistrer et synchroniser."},
    {"prefs.tracker.read_only.help",
     "Disables tracker-changing actions such as field edits, issue creation, "
     "comments, worklogs, and offline write replay. Enabled by default on first "
     "launch before setup.",
     u8"Désactive les actions modifiant le tracker : édition de champs, création de tickets, "
     u8"commentaires, temps passés et rejeu des écritures hors-ligne. Activé par défaut au "
     u8"premier lancement, avant la configuration."},
    {"prefs.tracker.inherit_jira.short", "Comma-separated Jira field ids.",
     u8"Identifiants de champs Jira séparés par des virgules."},
    {"prefs.tracker.inherit_jira.help",
     "Comma-separated Jira field ids copied from the last grid row when you "
     "click + New issue (e.g. description, priority, assignee, labels, "
     "components).",
     u8"Identifiants de champs Jira séparés par des virgules, copiés depuis la dernière ligne "
     u8"de la grille au clic sur + Nouveau ticket (ex. description, priority, assignee, labels, "
     u8"components)."},
    {"prefs.tracker.inherit_plane.short", "Comma-separated Plane field ids.",
     u8"Identifiants de champs Plane séparés par des virgules."},
    {"prefs.tracker.inherit_plane.help",
     "Comma-separated Plane field ids copied from the last grid row when you "
     "click + New issue (e.g. description, priority, assignee, labels).",
     u8"Identifiants de champs Plane séparés par des virgules, copiés depuis la dernière ligne "
     u8"de la grille au clic sur + Nouveau ticket (ex. description, priority, assignee, "
     u8"labels)."},
    {"prefs.tracker.inherit_github.short", "Comma-separated GitHub field ids.",
     u8"Identifiants de champs GitHub séparés par des virgules."},
    {"prefs.tracker.inherit_github.help",
     "Comma-separated GitHub field ids copied from the last grid row when you "
     "click + New issue (e.g. body, labels, assignees, milestone).",
     u8"Identifiants de champs GitHub séparés par des virgules, copiés depuis la dernière "
     u8"ligne de la grille au clic sur + Nouveau ticket (ex. body, labels, assignees, "
     u8"milestone)."},
    {"prefs.tracker.github_repo.short", "Repository name, e.g. \"Smatchet\".", u8"Nom du dépôt, ex. « Smatchet »."},
    {"prefs.tracker.github_repo.help",
     "Repository name, e.g. \"Smatchet\". Combined with Owner: fetches issues "
     "from github.com/<owner>/<repo>. Leave both empty for cross-repo "
     "/search/issues.",
     u8"Nom du dépôt, ex. « Smatchet ». Combiné avec Propriétaire : récupère les tickets de "
     u8"github.com/<owner>/<repo>. Laissez les deux vides pour la recherche multi-dépôts "
     u8"/search/issues."},
    {"prefs.tracker.views_note.help", "Query/JQL and column fields are configured in the Views dashboard.",
     u8"La requête/JQL et les champs de colonnes se configurent dans le tableau de bord des "
     u8"vues."},

    // Integrations tab — shortened MCP tooltips + (?) help bodies.
    {"prefs.integrations.mcp_bind.short", "Off: localhost only. On: binds 0.0.0.0.",
     u8"Off : localhost uniquement. On : écoute sur 0.0.0.0."},
    {"prefs.integrations.mcp_bind.help",
     "When off, MCP listens on localhost only (127.0.0.1). When on, it binds "
     "0.0.0.0 — reachable on your network. Set an auth token below if you enable "
     "this.",
     u8"Désactivé, MCP n'écoute que sur localhost (127.0.0.1). Activé, il écoute sur 0.0.0.0 — "
     u8"joignable sur votre réseau. Définissez un jeton d'authentification ci-dessous si vous "
     u8"l'activez."},
    {"prefs.integrations.mcp_token.short", "Clients must send the X-Smatchet-Token header.",
     u8"Les clients doivent envoyer l'en-tête X-Smatchet-Token."},
    {"prefs.integrations.mcp_token.help",
     "Clients must send this value in the X-Smatchet-Token header. Without a token the "
     "server answers nobody, unless mcp_require_token_on_loopback is off. Other machines "
     "need a token of at least 16 characters.",
     u8"Les clients doivent envoyer cette valeur dans l'en-tête X-Smatchet-Token. Sans jeton, le "
     u8"serveur ne répond à personne, sauf si mcp_require_token_on_loopback est désactivé. Les autres "
     u8"machines exigent un jeton d'au moins 16 caractères."},
    {"prefs.integrations.mcp_token.generate", "Generate", u8"Générer"},
    {"prefs.integrations.mcp_token.generate.tip",
     "Fills in a random token that cannot be guessed. Use Show to read it for your MCP client.",
     u8"Insère un jeton aléatoire impossible à deviner. Utilisez Show pour le lire et le donner à votre client MCP."},
    {"prefs.integrations.mcp_token.too_short",
     "This token is too short for the LAN: other machines are refused. Clear the field to generate one.",
     u8"Ce jeton est trop court pour le réseau local : les autres machines sont refusées. Videz le champ pour en "
     u8"générer un."},
    {"prefs.integrations.mcp_lua.short", "Lets MCP clients execute Lua. Off by default.",
     u8"Permet aux clients MCP d'exécuter du Lua. Désactivé par défaut."},
    {"prefs.integrations.mcp_lua.help",
     "Off by default. When enabled, MCP clients can execute Lua snippets or "
     "Scripts/*.lua via the built-in run_lua tool.",
     u8"Désactivé par défaut. Une fois activé, les clients MCP peuvent exécuter des extraits "
     u8"Lua ou Scripts/*.lua via l'outil intégré run_lua."},

    // Preferences footer — per-tab save-semantics line + (?) full explanation.
    {"prefs.footer.tracker.short", "Save & Sync writes this tab to disk and refreshes the tracker connection.",
     u8"Enregistrer & synchroniser écrit cet onglet sur le disque et actualise la connexion au "
     u8"tracker."},
    {"prefs.footer.integrations.short",
     "MCP settings save when changed. Runtime status: Automation -> Agent Bridge (MCP)...",
     u8"Les réglages MCP s'enregistrent dès modification. État d'exécution : Automation -> Agent "
     u8"Bridge (MCP)..."},
    {"prefs.footer.assistant.short",
     "Assistant settings use explicit Save / Discard. Unsaved edits show an * on the tab.",
     u8"Les réglages de l'assistant utilisent un Enregistrer / Annuler explicite. Les modifications "
     u8"non enregistrées affichent un * sur l'onglet."},
    {"prefs.footer.autosave.short", "Settings on this tab save automatically when changed.",
     u8"Les réglages de cet onglet s'enregistrent automatiquement dès modification."},
    {"prefs.footer.immediate.short", "Options on this tab apply and save immediately.",
     u8"Les options de cet onglet s'appliquent et s'enregistrent immédiatement."},
    {"prefs.footer.annotate.short", "This tab has its own Save settings and Reload settings buttons.",
     u8"Cet onglet possède ses propres boutons Save settings et Reload settings."},
    {"prefs.footer.save_sync.help",
     "Save & Sync writes the Tracker tab (and optional Integrations tab when enabled in this build) to "
     "disk and refreshes the tracker connection. Assistant, Whisper, Local database, Appearance, and template "
     "settings save automatically when changed. MCP runtime status: Automation -> Agent Bridge (MCP)... "
     "Log level and verbose logging: Inspect -> Runtime Log. The Annotate Analysis tab has its own Save "
     "settings and Reload settings buttons.",
     u8"Enregistrer & synchroniser écrit l'onglet Tracker (et l'onglet Integrations si activé dans "
     u8"cette version) sur le disque et actualise la connexion au tracker. Les réglages Assistant, "
     u8"Whisper, Base locale, Apparence et modèles s'enregistrent automatiquement dès "
     u8"modification. État d'exécution MCP : Automation -> Agent Bridge (MCP)... Niveau de "
     u8"journalisation et journaux détaillés : Inspect -> Runtime Log. L'onglet Annotate Analysis "
     u8"possède ses propres boutons Save settings et Reload settings."},

    // Templates tab — shortened tooltips + (?) help bodies.
    {"prefs.templates.longtext_preview.short", "Long-text editor opens in preview mode.",
     u8"L'éditeur de texte long s'ouvre en mode aperçu."},
    {"prefs.templates.longtext_preview.help",
     "When on, the long-text edit modal (description, callstack, custom "
     "textarea fields) opens showing the rendered preview. When off (default) "
     "it opens in edit mode. Ctrl+P cycles Edit/Split/Preview either way.",
     u8"Activé, la fenêtre d'édition de texte long (description, callstack, champs textarea "
     u8"personnalisés) s'ouvre sur l'aperçu rendu. Désactivé (défaut), elle s'ouvre en mode "
     u8"édition. Ctrl+P alterne Édition/Partagé/Aperçu dans les deux cas."},
    {"prefs.templates.duration_suggestions.short", "Default options for time-estimate dropdowns.",
     u8"Options par défaut des menus d'estimation de temps."},
    {"prefs.templates.duration_suggestions.help",
     "Customize the default options displayed in the dropdown menus for "
     "Original Estimate, Remaining Estimate, and Time Spent fields.",
     u8"Personnalise les options par défaut affichées dans les menus déroulants des champs "
     u8"Estimation initiale, Estimation restante et Temps passé."},

    // Perf panel — shortened tab intros + (?) help bodies.
    {"perf.cpu.intro.short", "Wall time per scoped UI path (smoothed).",
     u8"Temps réel par chemin UI instrumenté (lissé)."},
    {"perf.cpu.intro.help",
     "Wall time per scoped UI path; nested scopes overlap (not additive). "
     "Values use heavy time-based smoothing (~few second response) and 2 decimal places. "
     "Row order for Last (ms) uses 0.1 ms buckets so nearby scopes do not swap every frame.",
     u8"Temps réel par chemin UI instrumenté ; les portées imbriquées se recouvrent (non "
     u8"additives). Les valeurs utilisent un fort lissage temporel (réponse de quelques "
     u8"secondes) et 2 décimales. L'ordre des lignes pour Last (ms) utilise des paliers de "
     u8"0,1 ms pour éviter que des portées proches permutent à chaque image."},
    {"perf.network.intro.short", "HTTP traffic from this session of Smatchet.",
     u8"Trafic HTTP de cette session de Smatchet."},
    {"perf.network.intro.help",
     "Downloaded = response bodies; uploaded = request bodies for POST/PUT, or ~%llu B per "
     "Jira GET (estimate).",
     u8"Téléchargé = corps des réponses ; envoyé = corps des requêtes POST/PUT, ou ~%llu o par "
     u8"GET Jira (estimation)."},

    // Offline-queue unknown-conflict pane — shortened body + (?) help.
    {"offline.conflict_unknown.corrupt.short", "Conflict details could not be read.",
     u8"Les détails du conflit n'ont pas pu être lus."},
    {"offline.conflict_unknown.action.short", "Close keeps the edit queued; Discard drops it.",
     u8"Fermer garde la modification en file ; Abandonner la supprime."},
    {"offline.conflict_unknown.help",
     "This offline edit's conflict details could not be read (corrupt or stale data). "
     "To avoid overwriting either version with empty content, this conflict can't be "
     "resolved automatically. Close to leave the edit queued, or discard it to drop the "
     "queued change.",
     u8"Les détails du conflit de cette modification hors-ligne n'ont pas pu être lus (données "
     u8"corrompues ou périmées). Pour éviter d'écraser l'une ou l'autre version avec un contenu "
     u8"vide, ce conflit ne peut pas être résolu automatiquement. Fermez pour laisser la "
     u8"modification en file, ou abandonnez-la pour supprimer le changement en attente."},

    // AI assistant per-turn effort — shortened tooltip + (?) help.
    {"ai.turn_effort.short", "Per-turn OpenAI `reasoning_effort` override.",
     u8"Surcharge `reasoning_effort` OpenAI pour ce tour."},
    {"ai.turn_effort.help",
     "How long a reasoning model thinks, for the next messages. Sent to OpenAI reasoning "
     "models (o-series, GPT-5 and later), DeepSeek and local OpenAI-compatible "
     "servers; other models do not get it.",
     u8"Durée de réflexion d'un modèle de raisonnement, pour les prochains messages. Envoyé aux modèles de "
     u8"raisonnement d'OpenAI (série o, GPT-5 et suivants), à DeepSeek et aux serveurs locaux compatibles "
     u8"OpenAI ; les autres modèles ne le reçoivent pas."},

    // Bug-report screenshot redaction — (?) help body.
    {"bugreport.screenshot_redaction.help",
     "The screenshot is captured with all text rendered as blocks (██) — sharp, "
     "layout-preserving, no readable text. Images and attachment previews are left out. "
     "The app's own icons, colour and the number of characters stay visible.",
     u8"La capture d'écran est prise avec tout le texte rendu en blocs (██) — nette, mise en "
     u8"page préservée, aucun texte lisible. Les images et les aperçus de pièces jointes n'y figurent pas. "
     u8"Les icônes de l'application, les couleurs et le nombre de caractères restent visibles."},

    // Update banner — shortened one-liner (no marker; only "standalone" dropped).
    {"update.banner.short", "A newer Smatchet release is available on GitHub.",
     u8"Une version plus récente de Smatchet est disponible sur GitHub."},

    {"views.active_view", "Active View", u8"Vue active"},
    {"views.view_name", "View Name", u8"Nom de la vue"},
    {"views.apply_sync", "Apply View & Sync", u8"Appliquer la vue et synchroniser"},
    {"views.create_new", "Create New View", u8"Créer une vue"},
    {"views.loading_fields", "Loading available fields...", u8"Chargement des champs disponibles..."},
    {"views.field_picker", "Field Picker", u8"Sélecteur de champs"},
    {"views.search_fields_hint", "Search by field id or name", u8"Rechercher par ID ou nom de champ"},
    {"views.selected_count", "Selected: %zu", u8"Sélectionnés : %zu"},
    {"views.visible_count", "Visible: %zu", u8"Visibles : %zu"},
    {"views.select_all_visible", "Select All Visible", u8"Tout sélectionner visible"},
    {"views.clear_visible", "Clear Visible", u8"Effacer visible"},
    {"views.no_catalog", "No field catalog loaded yet.", u8"Aucun catalogue de champs chargé."},
    {"views.no_fields_match", "No fields match current search.", u8"Aucun champ ne correspond à la recherche."},
    {"views.basic_fields", "Basic Fields", u8"Champs de base"},
    {"views.system_fields", "System Fields", u8"Champs système"},
    {"views.custom_fields", "Custom Fields", u8"Champs personnalisés"},
    {"views.id_always_selected", "ID (id, always selected)", u8"ID (id, toujours sélectionné)"},
    {"views.columns.drag_hint", "— drag the handle", u8"— faites glisser la poignée"},
    {"views.columns.drag_or_keys_hint", "— drag the handle, or select a row and press %s / %s",
     u8"— faites glisser la poignée, ou sélectionnez une ligne et appuyez sur %s / %s"},
    {"views.column_order", "Column Order", u8"Ordre des colonnes"},
    {"views.remove_column_hint", "(right-click a grid column header to remove it from the view)",
     u8"(clic droit sur un en-tête de colonne de la grille pour la retirer de la vue)"},
    {"views.remove_column", "Remove column from view", u8"Retirer la colonne de la vue"},
    {"views.move_up", "Move Up", u8"Monter"},
    {"views.move_down", "Move Down", u8"Descendre"},
    {"views.no_views", "No views available.", u8"Aucune vue disponible."},
    {"views.prev_query_tip", "Run the previous query from navigation history.",
     u8"Exécuter la requête précédente de l'historique de navigation."},
    {"views.next_query_tip", "Run the next query from navigation history.",
     u8"Exécuter la requête suivante de l'historique de navigation."},
    {"views.query", "Query", u8"Requête"},
    {"views.jql", "JQL", u8"JQL"},
    {"views.plane_filter", "Plane filter", u8"Filtre Plane"},
    {"views.apply_query", "Apply Query", u8"Appliquer la requête"},
    {"views.apply_jql", "Apply JQL", u8"Appliquer le JQL"},
    {"views.clear_query", "Clear query", u8"Effacer la requête"},
    {"views.open_query_tip", "Open this query in tracker.", u8"Ouvrir cette requête dans le suivi."},
    {"views.save_query_tip", "Save this query on the active view and sync issues.",
     u8"Enregistrer cette requête dans la vue active et synchroniser les tickets."},

    {"bulk.source", "Source:", u8"Source :"},
    {"bulk.load_file", "Load file", u8"Charger un fichier"},
    {"bulk.paste_clipboard", "Paste clipboard", u8"Coller le presse-papiers"},
    {"bulk.parse_preview", "Parse preview", u8"Analyser l'aperçu"},
    {"bulk.preview_stale",
     "The text changed after this preview was made. Run import still sends the rows below; press Parse preview to read "
     "the text again.",
     u8"Le texte a changé depuis cet aperçu. Lancer l'import envoie toujours les lignes ci-dessous ; appuyez sur "
     u8"Analyser l'aperçu pour relire le texte."},
    {"bulk.run_import", "Run import", u8"Lancer l'import"},
    {"bulk.source_help", "Paste / edit source text here (headers = field ids or display names):",
     u8"Collez / modifiez le texte source ici (en-têtes = IDs ou noms de champs) :"},
    {"bulk.destination", "Destination path (for Save):", u8"Chemin de destination (pour Enregistrer) :"},
    {"bulk.copy_clipboard", "Copy to clipboard", u8"Copier dans le presse-papiers"},
    {"bulk.save_file", "Save to file", u8"Enregistrer dans un fichier"},
    {"bulk.headers_note", "Headers are field ids; import can read them back.",
     u8"Les en-têtes sont des IDs de champs ; l'import peut les relire."},

    {"audit.file", "Audit file: %s", u8"Fichier d'audit : %s"},
    {"audit.action", "Action", u8"Action"},
    {"audit.result", "Result", u8"Résultat"},
    {"audit.all", "All", u8"Tout"},
    {"audit.success", "Success", u8"Succès"},
    {"audit.failure", "Failure", u8"Échec"},
    {"audit.newest_first", "Newest first", u8"Plus récents d'abord"},
    {"audit.rows_page", "Rows/page", u8"Lignes/page"},
    {"audit.prev_page", "Prev##auditPage", u8"Préc.##auditPage"},
    {"audit.next_page", "Next##auditPage", u8"Suiv.##auditPage"},
    {"audit.page_count", "Page %d/%d (%zu rows)", u8"Page %d/%d (%zu lignes)"},
    {"audit.copy_filtered", "Copy filtered table (TSV)", u8"Copier le tableau filtré (TSV)"},
    {"audit.copy_row_json", "Copy audit row JSON", u8"Copier la ligne d'audit JSON"},

    // error-message-quality-pass — UI-layer error strings (tracker-layer .Error text stays
    // English by the README § Localization contract: backend error details render as-is).
    {"toast.settings", "Settings", u8"Paramètres"},
    {"config.parse_failed",
     "Your settings file (%s) could not be read, so defaults are in use. Fix the file, or open Preferences and "
     "Save to rewrite it.",
     u8"Votre fichier de paramètres (%s) n'a pas pu être lu ; les valeurs par défaut sont utilisées. Corrigez le "
     u8"fichier, ou ouvrez les Préférences et enregistrez pour le réécrire."},
    {"config.unreadable",
     "Your settings file (%s) could not be opened, so defaults are in use. To protect it, "
     "changes to settings are not saved in this session. Make sure no other program holds the "
     "file and that you have access to it, then restart Smatchet.",
     u8"Votre fichier de paramètres (%s) n'a pas pu être ouvert ; les valeurs par défaut sont utilisées. Pour le "
     u8"protéger, les modifications des paramètres ne sont pas enregistrées pendant cette session. Vérifiez "
     u8"qu'aucun autre programme n'utilise le fichier et que vous y avez accès, puis redémarrez Smatchet."},
    {"config.write_failed",
     "Some settings could not be saved to disk (see the log). If this persists, check free disk space and that the "
     "settings files are not locked.",
     u8"Certains paramètres n'ont pas pu être enregistrés sur le disque (voir le journal). Si le problème "
     u8"persiste, vérifiez l'espace disque libre et que les fichiers de paramètres ne sont pas verrouillés."},
    {"layout.unreadable",
     "The file with your saved views or panes (%s) could not be opened, so defaults are in use. To "
     "protect it, changes to it are not saved in this session. Make sure no other program holds the "
     "file and that you have access to it, then restart Smatchet.",
     u8"Le fichier de vos vues ou volets enregistrés (%s) n'a pas pu être ouvert ; les valeurs par défaut sont "
     u8"utilisées. Pour le protéger, ses modifications ne sont pas enregistrées pendant cette session. Vérifiez "
     u8"qu'aucun autre programme n'utilise le fichier et que vous y avez accès, puis redémarrez Smatchet."},
    {"layout.damaged",
     "The file with your saved views or panes (%s) is damaged, so defaults are in use. Before it is "
     "replaced, a copy is kept next to it with \"corrupt\" in its name.",
     u8"Le fichier de vos vues ou volets enregistrés (%s) est endommagé ; les valeurs par défaut sont utilisées. "
     u8"Avant son remplacement, une copie est conservée à côté, avec « corrupt » dans son nom."},
    {"updates.check_failed",
     "Update check failed — check your network connection and try again. You can also download releases from the "
     "GitHub page.",
     u8"Échec de la vérification des mises à jour — vérifiez votre connexion réseau et réessayez. Vous pouvez "
     u8"aussi télécharger les versions depuis la page GitHub."},
    {"prefs.assistant.test_internal_error", "the request could not be completed — check the endpoint URL and try again",
     u8"la requête n'a pas pu aboutir — vérifiez l'URL du point d'accès et réessayez"},
    {"fieldedit.unconfirmed",
     "Not confirmed. The tracker may still apply this change. Check the issue after the next sync.",
     u8"Non confirmé. Le suivi peut encore appliquer cette modification. Vérifiez le ticket après la prochaine "
     u8"synchronisation."},
    {"fieldedit.cache_unavailable",
     "Local cache is unavailable, so this edit cannot be applied. Restart Smatchet or check Preferences "
     "-> General -> Local database.",
     u8"Le cache local est indisponible ; cette modification ne peut pas être appliquée. Redémarrez Smatchet ou "
     u8"vérifiez Préférences -> Général -> Base locale."},
    {"offline.draft_is_update", "This entry changes %s. It cannot be opened as a new issue; retry it or discard it.",
     u8"Cette entrée modifie %s. Elle ne peut pas être ouverte comme nouveau ticket ; réessayez-la ou abandonnez-la."},
    {"offline.cache_recreating",
     "The local database is being recreated, so this cannot be queued offline right now. Retry in a moment.",
     u8"La base de données locale est en cours de recréation : cela ne peut pas être mis en file hors ligne "
     u8"pour l'instant. Réessayez dans un instant."},
    {"offline.cache_unavailable",
     "Local cache is unavailable, so this edit cannot be queued offline. Restart Smatchet or check Preferences -> "
     "General -> Local database.",
     u8"Le cache local est indisponible ; cette modification ne peut pas être mise en file hors ligne. Redémarrez "
     u8"Smatchet ou vérifiez Préférences -> Général -> Base locale."},
    {"offline.cache_session_only",
     "The local database could not be opened, so this cannot be queued offline. Restart Smatchet or check Preferences "
     "-> General -> Local database.",
     u8"La base de données locale n'a pas pu être ouverte : cela ne peut pas être mis en file hors ligne. Redémarrez "
     u8"Smatchet ou vérifiez Préférences -> Général -> Base locale."},
    {"offline.cache_opening",
     "The local database is still opening, so this cannot be queued offline right now. Retry in a moment.",
     u8"La base de données locale est encore en cours d'ouverture : cela ne peut pas être mis en file hors ligne "
     u8"pour l'instant. Réessayez dans un instant."},
    {"toast.local_cache", "Local database", u8"Base de données locale"},
    {"cache.opening_cue", "Opening the local database...", u8"Ouverture de la base de données locale..."},
    {"prefs.local_db.retry", "Retry opening", u8"Réessayer l'ouverture"},
    {"prefs.local_db.retry_tooltip", "Try the database file again without restarting.",
     u8"Réessayer d'ouvrir le fichier de base de données sans redémarrer."},
    {"prefs.local_db.session_only",
     "The database could not be opened (%s). Smatchet is using a temporary cache for this session, so edits cannot "
     "be saved offline. Fix the cause, then use Retry or restart Smatchet.",
     u8"La base de données n'a pas pu être ouverte (%s). Smatchet utilise un cache temporaire pour cette session : "
     u8"les modifications ne peuvent pas être enregistrées hors ligne. Corrigez la cause, puis utilisez Réessayer ou "
     u8"redémarrez Smatchet."},
    {"prefs.local_db.recreate_legacy",
     "Unavailable while this session uses a cache file from an older location. Restart Smatchet to move it first.",
     u8"Indisponible tant que cette session utilise un fichier de cache d'un ancien emplacement. Redémarrez "
     u8"Smatchet pour le déplacer d'abord."},
    {"prefs.local_db.repair", "Repair local database", u8"Réparer la base de données locale"},
    {"prefs.local_db.repair_suggested",
     "A write to the local database reported damage. Repair moves the damaged file aside and carries your queued "
     "offline changes over to a fresh database; cached issues are fetched again.",
     u8"Une écriture dans la base de données locale a signalé un dommage. La réparation met le fichier endommagé de "
     u8"côté et reporte vos modifications hors ligne en file dans une nouvelle base ; les tickets en cache sont "
     u8"récupérés à nouveau."},
    {"prefs.local_db.repair_tooltip",
     "Move the damaged database file aside (it is kept next to the database) and start a fresh one with your queued "
     "changes.",
     u8"Met de côté le fichier de base de données endommagé (il est conservé à côté de la base) et en démarre une "
     u8"nouvelle avec vos modifications en file."},
    {"cache.notice.repair_suggested",
     "The local database reported damage. Open Preferences > General and choose \"Repair local database\" to keep your "
     "queued changes.",
     u8"La base de données locale a signalé un dommage. Ouvrez Préférences > Général et choisissez « Réparer la base "
     u8"de données locale » pour conserver vos modifications en file."},
    {"prefs.local_db.last_rebuilt", "The database was damaged and has been rebuilt. The damaged copy is kept at %s.",
     u8"La base de données était endommagée et a été reconstruite. La copie endommagée est conservée à "
     u8"l'emplacement %s."},
    {"prefs.local_db.using_legacy",
     "This session is using the cache file left at %s because it could not be copied to the current location just "
     "now. Restart Smatchet to move it.",
     u8"Cette session utilise le fichier de cache laissé à l'emplacement %s, car il n'a pas pu être copié vers "
     u8"l'emplacement actuel pour l'instant. Redémarrez Smatchet pour le déplacer."},
    {"cache.notice.older_queue",
     "An older version of Smatchet left {rows} unsent change(s) in {path}. Open Preferences > General and choose "
     "\"Take "
     "over unsent changes\" to send them from this version.",
     u8"Une version antérieure de Smatchet a laissé {rows} modification(s) non envoyée(s) dans {path}. Ouvrez "
     u8"Préférences > Général et choisissez « Reprendre les modifications non envoyées » pour les envoyer depuis cette "
     u8"version."},
    {"cache.notice.older_not_told",
     "The older cache file {path} could not be changed. Do not go back to an older version of Smatchet for now: it "
     "would send changes again that this version has taken over.",
     u8"L'ancien fichier de cache {path} n'a pas pu être modifié. Ne revenez pas à une version antérieure de Smatchet "
     u8"pour l'instant : elle enverrait une seconde fois des modifications reprises par cette version."},
    {"cache.handed_over_note",
     "A newer version of Smatchet took this change over into the database '{path}' and sends it from there. Restore it "
     "here only if you do not use that version any more, and check the tracker first.",
     u8"Une version plus récente de Smatchet a repris cette modification dans la base de données « {path} » et "
     u8"l'envoie "
     u8"depuis celle-ci. Ne la restaurez ici que si vous n'utilisez plus cette version, et vérifiez d'abord dans le "
     u8"tracker."},
    {"cache.take_over.busy", "The local cache is busy; try again in a moment.",
     u8"Le cache local est occupé ; réessayez dans un instant."},
    {"cache.take_over.none", "There are no changes to take over.", u8"Il n'y a aucune modification à reprendre."},
    {"cache.take_over.failed", "The unsent changes could not be taken over: %s",
     u8"Les modifications non envoyées n'ont pas pu être reprises : %s"},
    {"cache.take_over.in_use",
     "The older cache file %s is in use or cannot be read right now. Close the older version of Smatchet and try "
     "again.",
     u8"L'ancien fichier de cache %s est utilisé ou illisible pour le moment. Fermez la version antérieure de Smatchet "
     u8"et réessayez."},
    {"cache.take_over.unreadable",
     "Not every unsent change in the older cache file %s could be taken over. The rest stays in that file.",
     u8"Certaines modifications non envoyées de l'ancien fichier de cache %s n'ont pas pu être reprises. Elles restent "
     u8"dans ce fichier."},
    {"cache.take_over.parked",
     "%lld change(s) may have been sent already. They are in the failed list; check the tracker before you restore "
     "them.",
     u8"%lld modification(s) ont peut-être déjà été envoyées. Elles sont dans la liste des échecs ; vérifiez dans "
     u8"l'outil de suivi avant de les restaurer."},
    {"prefs.local_db.older_unreadable",
     "The older cache file %s could not be checked for unsent changes. Starting Smatchet once with the setup that used "
     "this file can recover them.",
     u8"Impossible de vérifier si l'ancien fichier de cache %s contient des modifications non envoyées. Démarrer une "
     u8"fois Smatchet avec la configuration qui utilisait ce fichier peut permettre de les récupérer."},
    {"cache.take_over.done", "%lld unsent change(s) are in the offline queue now.",
     u8"%lld modification(s) non envoyée(s) sont maintenant dans la file hors ligne."},
    {"prefs.local_db.older_not_told",
     "The older cache file %s could not be changed. Do not go back to an older version of Smatchet for now: it would "
     "send changes again that this version has taken over.",
     u8"L'ancien fichier de cache %s n'a pas pu être modifié. Ne revenez pas à une version antérieure de Smatchet pour "
     u8"l'instant : elle enverrait une seconde fois des modifications reprises par cette version."},
    {"prefs.local_db.older_queue",
     "An older version of Smatchet left %lld unsent change(s) in %s. Only that version sends them, unless you take "
     "them over.",
     u8"Une version antérieure de Smatchet a laissé %lld modification(s) non envoyée(s) dans %s. Seule cette ancienne "
     u8"version les envoie, sauf si vous les reprenez."},
    {"prefs.local_db.take_over", "Take over unsent changes", u8"Reprendre les modifications non envoyées"},
    {"prefs.local_db.taking_over", "Taking over the changes...", u8"Reprise des modifications..."},
    {"prefs.local_db.take_over_tooltip",
     "Move them to this version's offline queue, which sends them. The older version lists them as failed and does not "
     "send them.",
     u8"Les déplacer dans la file hors ligne de cette version, qui les envoie. La version antérieure les affiche comme "
     u8"échouées et ne les envoie pas."},
    {"prefs.local_db.imported_from", "Copied from the cache file left at %s.",
     u8"Copié depuis le fichier de cache laissé à l'emplacement %s."},
    {"prefs.local_db.other_caches", "Another older cache file was found at %s and was not used.",
     u8"Un autre ancien fichier de cache a été trouvé à l'emplacement %s et n'a pas été utilisé."},
    {"prefs.local_db.recreate_unavailable",
     "Unavailable while the database cannot be opened: there is no file to recreate.",
     u8"Indisponible tant que la base de données ne peut pas être ouverte : il n'y a aucun fichier à recréer."},
    {"cache.notice.session_only",
     "The local database at {path} could not be opened ({error}). Smatchet is using a temporary cache for this "
     "session: edits cannot be saved offline until it opens.",
     u8"La base de données locale {path} n'a pas pu être ouverte ({error}). Smatchet utilise un cache temporaire "
     u8"pour cette session : les modifications ne peuvent pas être enregistrées hors ligne tant qu'elle n'est pas "
     u8"ouverte."},
    {"cache.notice.rebuilt",
     "The local database was damaged and has been rebuilt. The damaged copy is kept at {quarantined}.",
     u8"La base de données locale était endommagée et a été reconstruite. La copie endommagée est conservée dans "
     u8"{quarantined}."},
    {"cache.notice.rebuilt_salvaged",
     "The local database was damaged and has been rebuilt. {rows} queued item(s) were recovered. The damaged copy "
     "is kept at {quarantined}.",
     u8"La base de données locale était endommagée et a été reconstruite. {rows} élément(s) en file ont été "
     u8"récupéré(s). La copie endommagée est conservée dans {quarantined}."},
    {"cache.notice.rebuilt_salvage_incomplete",
     "The local database was damaged and has been rebuilt. {rows} queued item(s) were recovered, but some queued "
     "changes could not be. The damaged copy is kept at {quarantined}.",
     u8"La base de données locale était endommagée et a été reconstruite. {rows} élément(s) en file ont été "
     u8"récupéré(s), mais certaines modifications en file n'ont pas pu l'être. La copie endommagée est conservée "
     u8"dans {quarantined}."},
    // #2591: the repair and recreate reports, with the rows, tables and detail placeholders the pure report builder
    // fills. Each English column is the English default of the builder's strings, and a test pins the two equal.
    {"toast.local_db_repaired", "Local database repaired: {rows} queued item(s) carried over; refreshing issues.",
     u8"Base locale réparée : {rows} élément(s) en file reporté(s) ; actualisation des tickets."},
    {"toast.local_db_repaired_incomplete", "Could not read part of: {tables}.",
     u8"Impossible de lire une partie de : {tables}."},
    {"toast.local_db_not_repaired", "Local cache was not repaired: {detail}",
     u8"La base locale n'a pas été réparée : {detail}"},
    {"toast.local_db_repair_moved_aside",
     "The damaged local cache was moved aside, but the new database could not be set up: {detail}",
     u8"La base locale endommagée a été mise de côté, mais la nouvelle base n'a pas pu être créée : {detail}"},
    {"toast.local_db_not_recreated", "Local cache was not recreated: {detail}",
     u8"La base locale n'a pas été recréée : {detail}"},
    {"toast.local_db_wiped_not_set_up",
     "Local cache was wiped (cached issues and queued offline edits are gone) but the new database could not be set "
     "up: {detail} Run sync.full or restart to refill it.",
     u8"La base locale a été effacée (les tickets en cache et les modifications hors ligne en file sont perdus), mais "
     u8"la nouvelle base n'a pas pu être créée : {detail} Lancez sync.full ou redémarrez pour la remplir à nouveau."},
    {"toast.local_db_recreated_leftover", "Local database recreated; refreshing issues. ",
     u8"Base locale recréée ; actualisation des tickets. "},
    // #2591: why a repair, recreate or reopen cannot start. The English is the literal the refusal returns (the start
    // refusals of Sync/CacheRecreateReportPure.h and the reopen refusals of AppController). The toast renderer
    // translates a message by its English source, so these rows are looked up by that text.
    {"cache.refusal.no_path", "Local cache database path is not set.",
     u8"Le chemin de la base de données du cache local n'est pas défini."},
    {"cache.refusal.shutting_down", "Application is shutting down.", u8"L'application est en cours de fermeture."},
    {"cache.refusal.already_recreating", "The local cache is already being recreated.",
     u8"Le cache local est déjà en cours de recréation."},
    {"cache.refusal.opening", "The local cache is still opening. Try again in a moment.",
     u8"Le cache local est encore en cours d'ouverture. Réessayez dans un instant."},
    {"cache.refusal.legacy_path",
     "This session is using a cache file from an older location, so it cannot be recreated. Restart Smatchet to move "
     "it to the current location first.",
     u8"Cette session utilise un fichier de cache d'un ancien emplacement : il ne peut donc pas être recréé. "
     u8"Redémarrez Smatchet pour d'abord le déplacer vers l'emplacement actuel."},
    {"cache.refusal.not_open",
     "The local cache is not open on its database file, so it cannot be recreated. Restart Smatchet after fixing the "
     "cause.",
     u8"Le cache local n'est pas ouvert sur son fichier de base de données : il ne peut donc pas être recréé. "
     u8"Redémarrez Smatchet après avoir corrigé la cause."},
    {"cache.refusal.no_damage", "No damage to the local cache has been reported, so there is nothing to repair.",
     u8"Aucun dommage n'a été signalé pour le cache local : il n'y a rien à réparer."},
    {"cache.refusal.already_open", "The local cache is already open.", u8"Le cache local est déjà ouvert."},
    {"cache.refusal.busy", "The local cache is busy; try again in a moment.",
     u8"Le cache local est occupé ; réessayez dans un instant."},
    // #2591: the sync toast and the Preferences strings that stayed English under fr-FR.
    {"toast.sync_complete_count", "Synchronized %zu issues successfully.", u8"%zu tickets synchronisés avec succès."},
    {"prefs.save_hint.save_and_sync", "Changes here apply after Save & Sync.",
     u8"Les modifications de cette section s'appliquent après « Enregistrer et synchroniser »."},
    {"prefs.save_hint.autosave", "Changes save automatically.",
     u8"Les modifications sont enregistrées automatiquement."},
    {"prefs.save_hint.immediate", "Changes apply immediately.", u8"Les modifications s'appliquent immédiatement."},
    {"prefs.save_hint.restart", "Changes take effect after restart.",
     u8"Les modifications prennent effet après un redémarrage."},
    {"prefs.save_hint.explicit_save", "Use this section's Save button to apply.",
     u8"Utilisez le bouton « Enregistrer » de cette section pour appliquer."},
    {"prefs.save_hint.annotate_detached", "Changes save when you finish editing a field.",
     u8"Les modifications s'enregistrent dès que vous terminez la saisie d'un champ."},
    {"prefs.search.hint", "Search settings...", u8"Rechercher dans les paramètres..."},
    {"prefs.search.clear", "Clear search", u8"Effacer la recherche"},
    // The slider's value format: SliderInt translates it by its English source, with the specifier guard.
    {"prefs.compact_threshold_days_format", "%d days", u8"%d jours"},
    // Preferences > General > Updates and Storage: widget labels and readouts translated by their English source.
    {"prefs.updates.check_auto", "Check for updates automatically", u8"Rechercher automatiquement les mises à jour"},
    {"prefs.updates.include_prerelease", "Include prerelease builds", u8"Inclure les préversions"},
    {"prefs.updates.include_prerelease_tooltip",
     "When enabled, startup and manual checks can target prerelease GitHub releases too.",
     u8"Si cette option est activée, les vérifications au démarrage et manuelles peuvent aussi cibler les "
     u8"préversions publiées sur GitHub."},
    {"prefs.updates.check_now", "Check for Updates Now", u8"Rechercher les mises à jour maintenant"},
    {"prefs.updates.checking", "(checking...)", u8"(vérification...)"},
    {"prefs.updates.skipped_version", "Skipped version: %s", u8"Version ignorée : %s"},
    {"prefs.updates.clear_skipped", "Clear skipped version", u8"Effacer la version ignorée"},
    {"prefs.updates.release_repo", "GitHub release repo: %s", u8"Dépôt des versions GitHub : %s"},
    {"prefs.storage.mode", "Storage mode", u8"Mode de stockage"},
    {"prefs.storage.restart_unreal", "Restart Unreal Editor for the storage-mode change to take effect.",
     u8"Redémarrez l'éditeur Unreal pour appliquer le changement de mode de stockage."},
    {"prefs.storage.restart_now", "Restart Smatchet now", u8"Redémarrer Smatchet maintenant"},
    {"prefs.storage.restart_note", "(spawns a new instance and exits this one)",
     u8"(lance une nouvelle instance et ferme celle-ci)"},
    {"prefs.storage.writable_dir", "Current writable directory: %s", u8"Dossier inscriptible actuel : %s"},
    {"prefs.storage.marker_file", "Marker file: %s", u8"Fichier marqueur : %s"},
    {"prefs.whisper.test_internal_error", "the request could not be completed — check the API key and try again",
     u8"la requête n'a pas pu aboutir — vérifiez la clé API et réessayez"},
    {"bulk.create_failed_no_detail", "the Tracker rejected this row without details — check required fields and retry",
     u8"le suivi a rejeté cette ligne sans détails — vérifiez les champs obligatoires et réessayez"},
    {"bulk.file_open_failed", "Could not open \"%s\" — check that the file exists and is readable.",
     u8"Impossible d'ouvrir « %s » — vérifiez que le fichier existe et qu'il est lisible."},
    {"bulk.file_write_failed", "Could not write \"%s\" — check permissions and free space.",
     u8"Impossible d'écrire « %s » — vérifiez les autorisations et l'espace disponible."},

    {"ai.select_ticket", "Select a ticket to see AI insights.", u8"Sélectionnez un ticket pour voir les analyses IA."},
    {"ai.analyzing", "Analyzing: %s", u8"Analyse : %s"},
    {"ai.selected_fields", "Selected Fields", u8"Champs sélectionnés"},
    {"ai.model", "Model: %s", u8"Modèle : %s"},
    {"ai.endpoint", "Endpoint: %s", u8"Point de terminaison : %s"},
    {"ai.generate_action_plan", "Generate Action Plan", u8"Générer un plan d'action"},
    {"ai.clear_context", "Clear Context", u8"Effacer le contexte"},
    {"ai.thinking", "AI is thinking...", u8"L'IA réfléchit..."},
    {"ai.paste_truncated.title", "Paste truncated", u8"Collage tronqué"},
    {"ai.paste_truncated.body", "%d KB dropped (input limit %d KB)", u8"%d Ko supprimés (limite de saisie %d Ko)"},
    {"ai.input_full.title", "Message box is full", u8"Zone de message pleine"},
    {"ai.input_full.body", "New text is not added (input limit %d KB)",
     u8"Le nouveau texte n'est pas ajouté (limite de saisie %d Ko)"},

    {"log.min_level", "Min log level", u8"Niveau minimal du journal"},
    {"log.tracker_bodies", "Log Tracker HTTP bodies (truncated)", u8"Journaliser les corps HTTP du suivi (tronqués)"},
    {"log.p4_stdout", "Log Perforce p4 stdout (truncated, Trace level)",
     u8"Journaliser stdout de Perforce p4 (tronqué, niveau Trace)"},
    {"log.clear", "Clear Log", u8"Effacer le journal"},
    {"log.copy_log", "Copy log", u8"Copier le journal"},
    {"log.copy_log_tip", "Copy the full application log to the clipboard.",
     u8"Copier l'intégralité du journal de l'application dans le presse-papiers."},
    {"log.auto_scroll", "Auto-scroll", u8"Défilement automatique"},
    {"log.application_log", "(application log)", u8"(journal de l'application)"},

    {"attachment.count", "Attachments: %d", u8"Pièces jointes : %d"},
    {"attachment.preview_error", "Preview error", u8"Erreur d'aperçu"},
    {"attachment.loading", "Loading...", u8"Chargement..."},
    {"attachment.metadata", "Metadata", u8"Métadonnées"},
    {"attachment.image", "Image", u8"Image"},
    {"attachment.file", "File", u8"Fichier"},
    {"attachment.preview_failed", "preview failed", u8"échec de l'aperçu"},
    {"attachment.unavailable_offline", "Not downloaded yet \xE2\x80\x94 available once online",
     u8"Pas encore téléchargé — disponible une fois en ligne"},
    {"attachments.chip.preparing", "(preparing...)", u8"(préparation...)"},
    {"attachments.chip.preparing_many", "%zu files", u8"%zu fichiers"},
    {"attachments.chip.pasted", "Pasted", u8"Collé"},
    {"attachments.chip.not_attached", "Not attached", u8"Non joint"},
    {"attachments.chip.gone", "The file is no longer available", u8"Le fichier n'est plus disponible"},
    {"attachments.chip.remove", "Remove this attachment", u8"Retirer cette pièce jointe"},
    {"attachments.chip.dismiss", "Dismiss", u8"Ignorer"},
    {"attachments.toast.title", "Attachments", u8"Pièces jointes"},
    {"attachments.unsupported", "This tracker does not accept attachments from Smatchet yet",
     u8"Ce gestionnaire n'accepte pas encore les pièces jointes de Smatchet"},
    {"attachments.wait_send", "Not added: wait until the send finishes, then add the files again",
     u8"Non ajouté : attendez la fin de l'envoi, puis ajoutez de nouveau les fichiers"},
    {"attachments.wait_preparing", "Wait until the files are ready", u8"Attendez que les fichiers soient prêts"},
    {"attachments.replay_created_title", "Created %s", u8"%s créé"},

    {"new_issue.add", "+ New issue", u8"+ Nouveau ticket"},
    {"new_issue.add_button", "+ New Issue", u8"+ Nouveau ticket"},
    {"new_issue.new", "[new]", u8"[nouveau]"},
    {"new_issue.create_failed_queue", "Create failed. Queue instead?", u8"Création échouée. Mettre en file ?"},
    {"new_issue.queue_offline", "Queue offline", u8"Mettre en file hors ligne"},
    {"new_issue.add_attachment", "Add attachment...", u8"Ajouter une pièce jointe..."},
    {"new_issue.clear_all", "Clear all##clratt", u8"Tout effacer##clratt"},
    {"new_issue.choose", "(choose)", u8"(choisir)"},

    {"tracker.issue", "Issue:", u8"Ticket :"},
    {"tracker.no_watchers", "No watchers.", u8"Aucun observateur."},
    {"tracker.no_votes", "No votes.", u8"Aucun vote."},
    {"tracker.no_voters", "No voters to list.", u8"Aucun votant à afficher."},
    {"tracker.loading_watchers", "Loading watchers...", u8"Chargement des observateurs..."},
    {"tracker.loading_votes", "Loading votes...", u8"Chargement des votes..."},
    {"collab_list.offline", "The tracker is offline.", u8"Le tracker est hors ligne."},
    {"user_info.offline", "Not available offline \xE2\x80\x94 the tracker is unreachable.",
     u8"Indisponible hors ligne — le tracker est injoignable."},
    {"user_info.retry", "Retry", u8"Réessayer"},
    {"user_info.reload_members", "Reload", u8"Recharger"},
    {"user_info.not_loaded", "(not loaded)", u8"(non chargé)"},
    {"user_info.other_site",
     "This user is from another tracker site than the grid in use now. What was loaded stays here; open a user "
     "from the grid to look up someone on its site.",
     u8"Cet utilisateur vient d'un autre site que la grille utilisée maintenant. Ce qui a été chargé reste ici ; "
     u8"ouvrez un utilisateur depuis la grille pour consulter son site."},

    // issue-comments PR-A — backend-agnostic comments read/post modal + grid cell.
    {"comments.title", "Comments", u8"Commentaires"},
    {"comments.loading", "Loading comments...", u8"Chargement des commentaires..."},
    {"comments.none", "No comments yet.", u8"Aucun commentaire pour l'instant."},
    {"history.title", "History", u8"Historique"},
    {"history.none", "No history recorded.", u8"Aucun historique enregistré."},
    {"history.not_loaded", "The history of this issue is not loaded, so it is not known whether anything changed.",
     u8"L'historique de ce ticket n'est pas chargé : on ne sait pas s'il y a eu des changements."},
    {"comments.fetch_failed", "Failed to load comments.", u8"Impossible de charger les commentaires."},
    {"freshness.refreshing", "Refreshing\xE2\x80\xA6", u8"Actualisation…"},
    {"freshness.cached_offline", "Offline \xE2\x80\x94 showing saved data",
     u8"Hors ligne — données enregistrées affichées"},
    {"freshness.cached_stale", "Showing saved data", u8"Données enregistrées affichées"},
    {"freshness.loading_no_cache", "Loading\xE2\x80\xA6", u8"Chargement…"},
    {"freshness.unavailable", "Not available yet", u8"Pas encore disponible"},
    {"freshness.badge_cached", "(saved)", u8"(enregistré)"},
    {"freshness.badge_refreshing", "(refreshing)", u8"(actualisation)"},
    {"status.cue.checking", "Checking valid transitions\xE2\x80\xA6", u8"Vérification des transitions…"},
    {"status.cue.cached_workflow", "Saved workflow (last seen online)", u8"Flux enregistré (vu en ligne)"},
    {"status.cue.live_offline", "Valid moves as last fetched (offline)",
     u8"Transitions valides lors de la dernière récupération (hors ligne)"},
    {"status.cue.live_stale", "Valid moves as last fetched (the last check failed)",
     u8"Transitions valides lors de la dernière récupération (la dernière vérification a échoué)"},
    {"status.cue.all_statuses_offline", "All statuses shown \xE2\x80\x94 an invalid move is rejected when it syncs",
     u8"Tous les statuts affichés — un changement invalide sera refusé à la synchronisation"},
    {"comments.post_placeholder", "Write a comment (Markdown supported)...",
     u8"Écrire un commentaire (Markdown pris en charge)..."},
    {"comments.posting", "Posting comment...", u8"Publication du commentaire..."},
    {"comments.post_failed", "Failed to post comment.", u8"Impossible de publier le commentaire."},
    {"comments.disabled_readonly", "(disabled while offline/read-only)", u8"(désactivé hors ligne / en lecture seule)"},
    {"comments.cell_tooltip", "View / post comments", u8"Voir / publier des commentaires"},
    {"comments.queued_title", "Comment Queued", u8"Commentaire en file"},
    {"comments.posted_body", "Comment added.", u8"Commentaire ajouté."},
    {"comments.post_button", "Post Comment", u8"Publier le commentaire"},
    // Input UX Wave 2 (piece 4.4 and the view-switch hints): the key names and tooltips that were English-only.
    {"keys.ctrl_enter", "Ctrl+Enter", u8"Ctrl+Entrée"},
    {"keys.enter", "Enter", u8"Entrée"},
    {"keys.esc", "Esc", u8"Échap"},
    {"annotate.callstack_placeholder", "Paste a callstack, then press Ctrl+Enter to process it",
     u8"Collez une pile d'appels, puis appuyez sur Ctrl+Entrée pour la traiter"},
    {"annotate.callstack_no_frames", "No callstack frames recognised.", u8"Aucun appel reconnu dans la pile."},
    {"annotate.callstack_frames", "Frames recognised: %zu", u8"Appels reconnus : %zu"},
    {"worklog.desc_placeholder", "What did you work on? (optional)", u8"Sur quoi avez-vous travaillé ? (facultatif)"},
    {"views.sidebar_search_tooltip", "Up/Down pick a view; Enter opens it, or the first view listed.",
     u8"Haut/Bas choisissent une vue ; Entrée l'ouvre, ou la première vue de la liste."},
    {"menubar.palette_launcher", "Search commands, not issues", u8"Rechercher des commandes, pas des tickets"},
    {"menubar.palette_launcher_key", "Search commands, not issues (%s)",
     u8"Rechercher des commandes, pas des tickets (%s)"},
    {"cmdpalette.scope_switch_view", "Switch to view", u8"Basculer vers la vue"},
    {"cmdpalette.view_row_active", "active view", u8"vue active"},
    {"cmdpalette.hint_view", "Type a view name...", u8"Saisissez un nom de vue..."},
    {"cmdpalette.footer_hint_view", "Enter to switch · Esc to close · Up/Down to navigate",
     u8"Entrée pour basculer · Échap pour fermer · Haut/Bas pour naviguer"},
    {"cmdpalette.no_view_match", "No view matches \"%s\".", u8"Aucune vue ne correspond à « %s »."},
    {"views.apply_tip", "Save the view and sync issues.", u8"Enregistrer la vue et synchroniser les tickets."},
    {"views.apply_tip_key", "Save the view and sync issues (%s).",
     u8"Enregistrer la vue et synchroniser les tickets (%s)."},
    {"views.query_keys", "Enter runs the query without saving it  ·  %s saves the view",
     u8"Entrée exécute la requête sans l'enregistrer  ·  %s enregistre la vue"},
    {"views.delete", "Delete view", u8"Supprimer la vue"},
    {"views.save_refused", "View not saved", u8"Vue non enregistrée"},
    {"views.create_refused", "View not created", u8"Vue non créée"},
    {"gridsearch.clear_tip", "Empty the box (Esc in it)", u8"Vider la zone (Échap dans la zone)"},
    {"gridsearch.clear_tip_revert", "Empty the box and go back to the view's saved query (Esc in the box)",
     u8"Vider la zone et revenir à la requête enregistrée de la vue (Échap dans la zone)"},
    {"views.next_view_key", "Next view:", u8"Vue suivante :"},
    {"views.previous_view_key", "Previous view:", u8"Vue précédente :"},
    {"grid.sort_by.tooltip", "Sort by", u8"Trier par"},
    {"grid.view_selector.tooltip", "Switch active grid view", u8"Changer la vue active de la grille"},
    {"comments.unknown_author", "(unknown)", u8"(inconnu)"},
    {"comments.posting_title", "Posting comment", u8"Publication du commentaire"},
    {"comments.cached_partial", "Showing a saved summary (latest 20 comments)",
     u8"Résumé enregistré affiché (20 derniers commentaires)"},
    {"comments.unavailable_offline", "Comments are not available offline yet.",
     u8"Commentaires pas encore disponibles hors ligne."},
    {"comments.post_offline_hint",
     "Offline \xE2\x80\x94 your comment will be saved and posted when the tracker is reachable.",
     u8"Hors ligne — votre commentaire sera enregistré et publié à la reconnexion."},
    {"comments.queued_body", "Saved offline; it will be posted when the tracker is reachable.",
     u8"Enregistré hors ligne ; il sera publié à la reconnexion."},
    {"offline.account.send", "Send with the current key...", u8"Envoyer avec la clé actuelle..."},
    {"offline.account.send_short", "Send...", u8"Envoyer..."},
    {"offline.account.title", "Send this change?", u8"Envoyer cette modification ?"},
    {"offline.account.body", "It will be sent to the Linear workspace \"%s\". Check that the issue belongs to it.",
     u8"Elle sera envoyée à l'espace de travail Linear « %s ». Vérifiez que le ticket en fait partie."},
    {"offline.account.issue", "Issue", u8"Ticket"},
    {"offline.account.team", "New issue in team", u8"Nouveau ticket dans l'équipe"},
    {"offline.account.value", "New value", u8"Nouvelle valeur"},
    {"offline.account.own_team", "the team set in Preferences", u8"l'équipe définie dans les préférences"},
    {"offline.account.content", "Content", u8"Contenu"},
    {"offline.account.empty", "(empty)", u8"(vide)"},
    {"offline.account.watch", "Watch this issue", u8"Suivre ce ticket"},
    {"offline.account.confirm", "Send", u8"Envoyer"},
    {"offline.account.not_sent", "Not sent", u8"Non envoyé"},
    {"offline.account.changed", "The Linear key or account changed. Nothing was sent.",
     u8"La clé ou le compte Linear a changé. Rien n'a été envoyé."},
    {"offline.account.gone", "This change was modified or removed meanwhile. Nothing was sent.",
     u8"Cette modification a été changée ou supprimée entre-temps. Rien n'a été envoyé."},
    {"offline.account.failed", "This change could not be read or saved in the local database. Nothing was sent.",
     u8"Cette modification n'a pas pu être lue ou enregistrée dans la base locale. Rien n'a été envoyé."},
    {"offline.account.cannot_show",
     "Smatchet cannot show what this change would write, so it does not send it. Open a view of its workspace, or "
     "discard it.",
     u8"Smatchet ne peut pas afficher ce que cette modification écrirait et ne l'envoie donc pas. Ouvrez une vue de "
     u8"son espace de travail ou abandonnez-la."},
    {"offline.account.checking", "Checking which Linear account this API key belongs to.",
     u8"Vérification du compte Linear auquel appartient cette clé API."},
    {"offline.account.hidden", "Saved issues are hidden until then.",
     u8"Les tickets enregistrés sont masqués d'ici là."},
    {"offline.account.wait", "Your changes wait until Linear answers.",
     u8"Vos modifications attendent la réponse de Linear."},
    {"offline.hold.waiting", "Waiting", u8"En attente"},
    {"offline.hold.held", "Held", u8"Retenu"},
    {"offline.hold.no_key", "No Linear API key is set.", u8"Aucune clé API Linear n'est définie."},
    {"offline.hold.not_identified", "Linear has not said yet which workspace and user the current API key belongs to.",
     u8"Linear n'a pas encore indiqué à quel espace de travail et à quel utilisateur appartient la clé API actuelle."},
    {"offline.hold.other_workspace",
     "Written for another Linear workspace. An API key of that workspace sends it; Discard deletes it.",
     u8"Écrit pour un autre espace de travail Linear. Une clé API de cet espace l'envoie ; Abandonner le supprime."},
    {"offline.hold.other_user", "Written by another Linear user. An API key of that user sends it; Discard deletes it.",
     u8"Écrit par un autre utilisateur Linear. Une clé API de cet utilisateur l'envoie ; Abandonner le supprime."},
    {"offline.hold.unknown_account",
     "Smatchet does not know which Linear account this was written with. \"Send with the current key\" shows it to you "
     "first; Discard deletes it.",
     u8"Smatchet ne sait pas avec quel compte Linear ceci a été écrit. « Envoyer avec la clé actuelle » vous le montre "
     u8"d'abord ; Abandonner le supprime."},
    {"offline.waits_for_site",
     "Not sent: the settings name another site than this issue's. It waits in the offline queue until those settings "
     "are back.",
     u8"Non envoyé : les paramètres désignent un autre site que celui de ce ticket. L'élément attend dans la file "
     u8"hors ligne jusqu'au retour de ces paramètres."},
    {"offline.waits_for_key",
     "Not sent: the account of the API key has changed or is not known yet. It waits in the offline queue.",
     u8"Non envoyé : le compte de la clé API a changé ou n'est pas encore connu. L'envoi attend dans la file "
     u8"hors ligne."},
    {"comments.pending_badge", "(waiting to sync)", u8"(en attente de synchronisation)"},
    {"comments.failed_badge", "(failed \xE2\x80\x94 see Offline Queue)", u8"(échec — voir la file hors ligne)"},

    {"field.clear", "<clear>", u8"<effacer>"},
    {"field.clear_all", "<clear all>", u8"<tout effacer>"},
    {"field.parent_only", "<parent only>", u8"<parent uniquement>"},
    {"field.no_labels", "(no labels discovered yet)", u8"(aucune étiquette découverte)"},
    {"field.no_matching_labels", "(no matching labels)", u8"(aucune étiquette correspondante)"},
    {"field.required_tooltip", "Required field", u8"Champ obligatoire"},
    {"field.required_inline_hint", "(required)", u8"(obligatoire)"},
    {"field.no_options.unscoped_hint",
     "This view has no single project, so project-scoped options were not loaded. Add `project = KEY` to the "
     "view's JQL to load them.",
     u8"Cette vue ne cible pas un projet unique : les options liées au projet n'ont pas été chargées. Ajoutez "
     u8"`project = KEY` au JQL de la vue pour les charger."},
    // Shared value dropdown (FilterDropdown.cpp).
    {"dropdown.filter_hint", "Filter", u8"Filtrer"},
    {"dropdown.section.recent", "Recent", u8"Récents"},
    {"dropdown.section.all", "All", u8"Tous"},
    {"dropdown.add_fmt", "Add \"%s\"", u8"Ajouter « %s »"},
    {"dropdown.no_matches", "No matches", u8"Aucun résultat"},
    {"dropdown.no_options", "No options", u8"Aucune option"},
    {"dropdown.hint.navigate", "Navigate", u8"Naviguer"},
    {"dropdown.hint.select", "Select", u8"Choisir"},
    {"dropdown.hint.toggle", "Toggle", u8"Cocher"},
    {"dropdown.hint.done", "Done", u8"Terminé"},
    {"dropdown.hint.close", "Close", u8"Fermer"},
    {"worklog.log_work_button", "Log work", u8"Saisir le travail"},
    {"worklog.none", "No work logged yet. Click to log work.", u8"Aucun travail journalisé. Cliquez pour le saisir."},
    {"worklog.total", "Total Time Spent: %s\nClick to log work / edit estimates.",
     u8"Temps total passé : %s\nCliquez pour saisir le travail / modifier les estimations."},
    {"worklog.title", "Time tracking: %s", u8"Suivi du temps : %s"},
    {"worklog.original_estimate", "The original estimate for this work item was %s.",
     u8"L'estimation initiale de cet élément était %s."},
    {"worklog.time_spent", "Time spent *", u8"Temps passé *"},
    {"worklog.format_help", "Use the format: 2w 4d 6h 45m (w=weeks, d=days, h=hours, m=minutes)",
     u8"Utilisez le format : 2w 4d 6h 45m (w=semaines, d=jours, h=heures, m=minutes)"},
    {"worklog.time_remaining", "Time remaining", u8"Temps restant"},
    {"worklog.date_started", "Date started *", u8"Date de début *"},
    {"worklog.description", "Work description", u8"Description du travail"},
    {"worklog.templates", "Templates ▼", u8"Modèles ▼"},
    {"worklog.no_templates", "No templates configured in Preferences.",
     u8"Aucun modèle configuré dans les Préférences."},
    {"worklog.date_unreadable", "The start date cannot be read, so the worklog was not saved. Fix the date first.",
     u8"La date de début est illisible : le travail n'a pas été enregistré. Corrigez d'abord la date."},
    {"worklog.saving", "Saving worklog...", u8"Enregistrement du travail..."},
    {"worklog.click_hint", "Click to log work / edit estimates.",
     u8"Cliquez pour saisir le travail / modifier les estimations."},
    {"worklog.toast.saved_title", "Worklog saved", u8"Travail enregistré"},
    {"worklog.toast.failed_title", "Worklog failed", u8"Échec de l'enregistrement du travail"},
    {"worklog.toast.queued_title", "Worklog queued offline", u8"Travail mis en file hors ligne"},
    {"worklog.toast.queued_body", "Saved offline; it will be logged when the tracker is reachable.",
     u8"Enregistré hors ligne ; il sera journalisé quand le tracker sera joignable."},
    {"toast.prefs_saved", "Settings saved", u8"Paramètres enregistrés"},
    {"toast.prefs_saved.syncing", "Syncing issues with the new tracker settings.",
     u8"Synchronisation des tickets avec les nouveaux paramètres du tracker."},
    {"toast.prefs_nothing_to_save", "Nothing to save", u8"Rien à enregistrer"},
    {"toast.prefs_nothing_to_save.body", "Settings save as soon as you change them.",
     u8"Les paramètres sont enregistrés dès que vous les modifiez."},
    {"prefs.save_sync.nothing_to_save",
     "All changes are saved. Most settings save as soon as you change them; Save & Sync is only for Tracker "
     "connection, MCP server and Assistant edits.",
     u8"Toutes les modifications sont enregistrées. La plupart des paramètres sont enregistrés dès que vous les "
     u8"modifiez ; Enregistrer et synchroniser ne sert qu'aux modifications de la connexion au tracker, du serveur "
     u8"MCP et de l'Assistant."},
    {"toast.jira_extra_rejected", "Jira site not saved", u8"Site Jira non enregistré"},
    {"toast.jira_extra_rejected.body", "Empty, invalid or duplicate extra Jira domains were not saved.",
     u8"Les domaines Jira supplémentaires vides, invalides ou en double n'ont pas été enregistrés."},
    {"worklog.toast.review_title", "Worklog may already be logged", u8"Le travail est peut-être déjà enregistré"},
    {"worklog.toast.review_body",
     "The tracker did not answer, so the worklog may already be logged. Check the issue, then send or discard it "
     "in the Offline Queue panel.",
     u8"Le tracker n'a pas répondu : le travail est peut-être déjà enregistré. Vérifiez le ticket, puis envoyez-le "
     u8"ou supprimez-le dans le panneau File hors ligne."},
    {"worklog.cancel_inflight_tooltip",
     "The worklog request was already sent — closing this dialog won't cancel it. The result will appear as a "
     "notification.",
     u8"La demande de saisie du travail a déjà été envoyée — fermer cette boîte de dialogue ne l'annulera pas. "
     u8"Le résultat apparaîtra sous forme de notification."},

    {"date.edit_raw", "Edit raw ISO string:", u8"Modifier la chaîne ISO brute :"},
    {"date.apply_parsed", "Apply parsed value", u8"Appliquer la valeur analysée"},
    {"date.time_utc", "Time (UTC wall)", u8"Heure (UTC)"},
    {"date.raw_iso", "Raw ISO…", u8"ISO brut…"},

    {"mcp.select_copy", "Select text below and use Ctrl+C to copy.",
     u8"Sélectionnez le texte ci-dessous et utilisez Ctrl+C pour copier."},
    {"mcp.recent_actions", "Recent actions", u8"Actions récentes"},
    {"mcp.edit_prefs", "Edit MCP fields in Preferences → Connections → MCP server.",
     u8"Modifiez les champs MCP dans Préférences → Connexions → Serveur MCP."},

    {"lua.clear", "Clear", u8"Effacer"},
    {"lua.copy_clipboard", "Copy to Clipboard", u8"Copier dans le presse-papiers"},
    {"lua.auto_scroll", "Auto-scroll", u8"Défilement automatique"},
    {"lua.output", "Smatchet Automation Output", u8"Sortie de l'automatisation Smatchet"},
    {"lua.save_switch", "Save changes to the current script before switching?",
     u8"Enregistrer les changements du script courant avant de changer ?"},
    {"lua.no_actions", "No global actions registered.", u8"Aucune action globale enregistrée."},

    {"annotate.click_cl", "Click to open this changelist in p4vc.",
     u8"Cliquez pour ouvrir cette changelist dans p4vc."},
    {"annotate.loading_cl", "Loading CL info…", u8"Chargement des infos CL…"},
    {"annotate.no_describe", "(no describe details)", u8"(aucun détail describe)"},
    {"annotate.max_frames", "Max frames", u8"Nombre max de frames"},
    {"annotate.p4_executable", "P4 executable", u8"Exécutable P4"},
    {"annotate.p4vc_executable", "p4vc executable", u8"Exécutable p4vc"},
    {"annotate.timelapse_cmd", "Timelapse cmd (optional)", u8"Commande Timelapse (facultative)"},
    {"annotate.changelist_cmd", "Changelist cmd (optional)", u8"Commande changelist (facultative)"},
    {"annotate.ai_chat_url", "AI chat URL (optional)", u8"URL du chat IA (facultative)"},
    {"annotate.callstack_jira", "Callstack from Jira", u8"Pile d'appels depuis Jira"},
    {"annotate.callstack_field", "Callstack field id (optional)", u8"ID du champ de pile d'appels (facultatif)"},
    {"annotate.path_remap_from", "Path remap from", u8"Remapper le chemin depuis"},
    {"annotate.path_remap_to", "Path remap to", u8"Remapper le chemin vers"},
    {"annotate.save_settings", "Save settings", u8"Enregistrer les paramètres"},
    {"annotate.reload_settings", "Reload settings", u8"Recharger les paramètres"},
    {"annotate.ask_ai", "Ask AI", u8"Demander à l'IA"},
    {"annotate.user_unknown_offline", "Unknown (offline)", u8"Inconnu (hors ligne)"},
    {"annotate.user_unknown", "Unknown", u8"Inconnu"},
    {"annotate.user_unsure", "The tracker found people, but none of them is surely this Perforce user.",
     u8"Le tracker a trouvé des personnes, mais aucune n'est à coup sûr cet utilisateur Perforce."},
    {"annotate.assign_unknown_offline",
     "The tracker is offline and the saved user list has no match for this Perforce user.",
     u8"Le tracker est hors ligne et la liste d'utilisateurs enregistrée ne contient pas cet utilisateur Perforce."},
    {"annotate.export_json", "Export JSON", u8"Exporter JSON"},
    {"annotate.export_csv", "Export CSV", u8"Exporter CSV"},
    {"annotate.callstack", "Callstack", u8"Pile d'appels"},
    {"annotate.show_table", "Show Table", u8"Afficher le tableau"},
    {"annotate.show_raw", "Show Raw Text", u8"Afficher le texte brut"},
    {"annotate.at_changelist", "Before changelist (optional)", u8"Avant la changelist (facultatif)"},
    {"annotate.before_changelist", "Before changelist", u8"Avant la changelist"},
    {"annotate.or_day", "or day", u8"ou jour"},
    {"annotate.process", "Process", u8"Traiter"},
    {"annotate.assign_user", "Assign issue to user", u8"Assigner le ticket à l'utilisateur"},
    {"annotate.add_context_comment", "Add Annotate context comment",
     u8"Ajouter un commentaire de contexte d'annotation"},
    {"annotate.quick_templates", "Quick comment templates", u8"Modèles de commentaires rapides"},
    {"annotate.assign_and_comment", "Assign and add Annotate context",
     u8"Assigner et ajouter le contexte d'annotation"},
    {"annotate.groups", "Groups (best effort):", u8"Groupes (au mieux) :"},
    {"annotate.none_permitted", "(none or not permitted)", u8"(aucun ou non autorisé)"},

    // Project picker (draft + bulk import modal).
    {"draft.project", "Project", u8"Projet"},
    {"draft.project.placeholder", "(pick one)", u8"(choisir)"},
    {"draft.project.submit_disabled_tooltip", "Pick a project", u8"Choisir un projet"},

    // multi-grid-tabs Slice 2: dockable grid panes.
    {"pane.add.tooltip",
     "New grid pane (duplicates this pane; dock it as a tab or drag its tab to an edge for a side-by-side split)",
     u8"Nouveau panneau de grille (duplique ce panneau ; ancrez-le comme onglet ou faites glisser son onglet vers un "
     u8"bord pour une vue côte à côte)"},

    // Active-view JQL bar project pill (Jira only).
    {"view.projectPill.single", "Project: %s", u8"Projet : %s"},
    {"view.projectPill.multi", "Project: multi", u8"Projet : multiple"},
    {"view.projectPill.tooltip.single", "Active view is scoped to a single project. Click to switch project.",
     u8"La vue active est limitée à un seul projet. Cliquer pour changer de projet."},
    {"view.projectPill.tooltip.multi",
     "Active view spans multiple projects (or has no project clause). Click to pick a single project.",
     u8"La vue active couvre plusieurs projets (ou n'a aucune clause de projet). Cliquer pour choisir un seul projet."},
    {"view.projectPill.empty", "(no cached projects)", u8"(aucun projet en cache)"},

    // Bulk import modal.
    {"bulkImport.chooseProject.title", "Choose target project for bulk import",
     u8"Choisir le projet cible pour l'import en masse"},
    {"bulkImport.chooseProject.cancel", "Cancel", u8"Annuler"},
    {"bulkImport.chooseProject.confirm", "Use this project", u8"Utiliser ce projet"},

    // Whisper dictation — first-run setup banner + model picker (Phase C).
    // See docs/plans/shipped/whisper-dictation.md § Setup banner spec.
    {"whisper.banner.title",
     "Enable voice dictation? Push-to-talk transcribes into any text field. Optional, off by default. "
     "No audio leaves your machine when the local model is used.",
     u8"Activer la dictée vocale ? Une touche transcrit dans n'importe quel champ texte. Option désactivée par défaut. "
     u8"Aucun audio ne quitte votre machine avec le modèle local."},
    {"whisper.banner.enable", "Enable", u8"Activer"},
    {"whisper.banner.later", "Decide later", u8"Décider plus tard"},
    {"whisper.banner.disable", "No thanks", u8"Non merci"},
    {"whisper.banner.downloading", "Downloading speech model...", u8"Téléchargement du modèle vocal..."},
    {"whisper.banner.verifying", "Verifying download...", u8"Vérification du téléchargement..."},
    {"whisper.banner.pickModel", "Choose speech model:", u8"Choisir un modèle vocal :"},
    {"whisper.modelPicker.smaller", "Smaller, faster (40 MB)", u8"Plus petit, plus rapide (40 Mo)"},
    {"whisper.modelPicker.recommended", "Recommended (150 MB)", u8"Recommandé (150 Mo)"},
    {"whisper.modelPicker.higher", "Higher accuracy (500 MB)", u8"Précision supérieure (500 Mo)"},
    {"whisper.modelPicker.download", "Download + enable", u8"Télécharger et activer"},
    {"whisper.modelPicker.cancel", "Cancel", u8"Annuler"},

    {"agent.prefs.tabTitle", "Agentic", u8"Agentic"},
    {"agent.prefs.enableToggle", "Enable scheduled agentic triage", u8"Activer le tri agentique planifié"},
    {"agent.prefs.intervalLabel", "Interval:", u8"Intervalle :"},
    {"agent.prefs.intervalUnit", "seconds (60..3600)", u8"secondes (60..3600)"},
    {"agent.prefs.sourceLabel", "Source:", u8"Source :"},
    {"agent.prefs.queryLabel", "Query:", u8"Requête :"},
    {"agent.prefs.queryHint.github", "For github: OWNER/REPO of the repository to poll",
     u8"Pour github : OWNER/REPO du dépôt à interroger"},
    {"agent.prefs.githubPatLabel", "GitHub PAT:", u8"PAT GitHub :"},
    {"agent.prefs.githubPatHint", "Bearer token - needs `repo` + `issues` scope",
     u8"Jeton Bearer - portée `repo` + `issues` requise"},
    {"agent.prefs.lastPoll", "Last poll:", u8"Dernier sondage :"},
    {"agent.prefs.lastPollNever", "never", u8"jamais"},
    {"agent.prefs.nextPoll", "Next poll: ~in {0}", u8"Prochain sondage : ~dans {0}"},
    {"agent.prefs.runNow", "Run triage now", u8"Lancer le tri maintenant"},
    // Triage-feedback Preferences UI — manual-trigger in-flight indicator + last-run summary.
    {"agent.prefs.runNowInFlight", "Triage running", u8"Tri en cours"},
    {"agent.prefs.runNowDone", "Last run:", u8"Dernière exécution :"},
    {"agent.prefs.runNowFailed", "Last run failed:", u8"Dernière exécution échouée :"},
    // Context-doc section in the Agentic Preferences tab — Save / Generate buttons + heading.
    {"agent.prefs.contextDocSection", "Agentic triage context document",
     u8"Document de contexte pour le tri agentique"},
    {"agent.prefs.contextDocHint",
     "Prepended to every triage LLM request. Stored at %LOCALAPPDATA%/Smatchet/agentic-context.md.",
     u8"Ajouté en préambule à chaque requête LLM de tri. Stocké dans "
     u8"%LOCALAPPDATA%/Smatchet/agentic-context.md."},
    {"agent.prefs.contextDocSave", "Save", u8"Enregistrer"},
    {"agent.prefs.contextDocGenerate", "Generate from current project", u8"Générer à partir du projet actuel"},
    {"whisper.preferences.tabTitle", "Whisper", u8"Whisper"},
    {"whisper.preferences.enableToggle", "Enable voice dictation", u8"Activer la dictée vocale"},
    {"whisper.preferences.modeAuto", "Auto (local if present, cloud fallback)",
     u8"Auto (local si présent, repli vers le cloud)"},
    {"whisper.preferences.modeLocal", "Local only (no network)", u8"Local uniquement (hors réseau)"},
    {"whisper.preferences.modeCloud", "Cloud only (OpenAI)", u8"Cloud uniquement (OpenAI)"},
    {"whisper.preferences.model", "Speech model", u8"Modèle vocal"},
    {"whisper.preferences.modelPresent", "(installed)", u8"(installé)"},
    {"whisper.preferences.downloadModel", "Download model", u8"Télécharger le modèle"},
    {"whisper.preferences.cancelDownload", "Cancel download", u8"Annuler le téléchargement"},
    {"whisper.preferences.hotkey", "Push-to-talk hotkey", u8"Touche de dictée"},
    {"whisper.preferences.hotkeyReadonly", "Hotkey rebinding UI lands in Phase E. The active hotkey is:",
     u8"L'interface de redéfinition arrive en Phase E. La touche active est :"},
    {"whisper.preferences.hotkeyRebindButton", "Click to rebind", u8"Cliquez pour redéfinir"},
    {"whisper.preferences.hotkeyCapturing", "Press a key combo... (Esc to cancel)",
     u8"Appuyez sur une combinaison... (Échap pour annuler)"},
    {"whisper.preferences.hotkeyErrorModifiersOnly", "Hotkey must include a modifier key (Ctrl, Alt, Shift, or Win)",
     u8"La combinaison doit inclure une touche modificatrice (Ctrl, Alt, Maj ou Win)"},
    {"whisper.preferences.hotkeyErrorReserved", "That combo is reserved by the operating system",
     u8"Cette combinaison est réservée par le système d'exploitation"},
    {"whisper.preferences.hotkeyErrorParse", "Could not parse the captured key combo",
     u8"Impossible d'analyser la combinaison capturée"},
    {"whisper.statusBar.recording", "\xE2\x97\x8F REC", "\xE2\x97\x8F REC"},
    {"whisper.statusBar.recordingTooltip",
     "Recording for dictation — release hotkey to transcribe; press Esc to cancel",
     u8"Enregistrement de dictée — relâchez la touche pour transcrire ; Échap pour annuler"},
    {"whisper.overlay.recordingLabel", "\xE2\x97\x8F REC", "\xE2\x97\x8F REC"},
    {"whisper.overlay.holdHint", "hold hotkey", u8"maintenez la touche"},
    {"whisper.overlay.latchedHint", "press hotkey to stop", u8"appuyez sur la touche pour arrêter"},
    {"whisper.overlay.cancelButton", "Cancel (Esc)", u8"Annuler (Échap)"},
    {"whisper.preferences.apiKey", "OpenAI API key (cloud mode)", u8"Clé API OpenAI (mode cloud)"},
    {"whisper.preferences.apiKeyFallback", "(uses AI Assistant OpenAI key when empty)",
     u8"(utilise la clé OpenAI de l'assistant IA si vide)"},
    {"whisper.preferences.privacyHeading", "Privacy disclosure", u8"Information sur la confidentialité"},
    {"whisper.preferences.privacyLocal", "Local mode: audio stays on your machine; no network call is made.",
     u8"Mode local : l'audio reste sur votre machine ; aucun appel réseau."},
    {"whisper.preferences.privacyCloud", "Cloud mode: audio is uploaded to OpenAI for transcription.",
     u8"Mode cloud : l'audio est envoyé à OpenAI pour transcription."},
    {"whisper.preferences.privacyDisabled", "Disabled: no microphone access, no network call, no model download.",
     u8"Désactivé : aucun accès micro, aucun appel réseau, aucun téléchargement."},
    // Phase F — polished Preferences tab keys (hot rebind error / test connection /
    // language / trim / max-clip / auto-send / re-run setup banner).
    {"whisper.preferences.hotkeyErrorRebind", "Hotkey rebind failed: ", u8"Échec de la redéfinition de la touche : "},
    {"whisper.preferences.apiKey.testButton", "Test connection", u8"Tester la connexion"},
    {"whisper.preferences.testConnection.success", "Connected", u8"Connecté"},
    {"whisper.preferences.testConnection.failure", "Failed: ", u8"Échec : "},
    {"whisper.preferences.language.label", "Language:", u8"Langue :"},
    {"whisper.preferences.language.autoHint", "(or \"auto\" for autodetect)",
     u8"(ou « auto » pour détection automatique)"},
    {"whisper.preferences.trim.label", "Trim leading/trailing silence", u8"Couper les silences au début et à la fin"},
    {"whisper.preferences.maxClipSec.label", "Max clip length:", u8"Durée maximale du clip :"},
    {"whisper.preferences.maxClipSec.unit", "seconds", u8"secondes"},
    {"whisper.preferences.maxClipSec.hint", "(0 = no limit while you hold the key; max 600)",
     u8"(0 = sans limite tant que la touche est maintenue ; max 600)"},
    {"whisper.preferences.tapToggle.label", "Tap the hotkey to start and stop recording",
     u8"Un appui bref sur la touche démarre et arrête l'enregistrement"},
    {"whisper.preferences.autoSend.label", "Auto-send AI chat on punctuation (\".\", \"!\", \"?\")",
     u8"Envoi automatique du chat IA sur ponctuation (« . », « ! », « ? »)"},
    {"whisper.preferences.rerunSetup.button", "Re-run setup banner", u8"Relancer la bannière de configuration"},
    {"whisper.preferences.rerunSetup.tooltip", "Shows the voice dictation setup banner again",
     u8"Affiche de nouveau la bannière de configuration de la dictée vocale"},
    {"whisper.preferences.testE2E.hint",
     "(records 4 s; the cloud route uploads audio to OpenAI, the local route stays on-device)",
     u8"(enregistre 4 s ; la voie cloud envoie l'audio à OpenAI, la voie locale reste sur l'appareil)"},

    // user-facing-text-i18n-sweep — literals that previously bypassed the lookup
    // (raw ImGui calls, toast titles/messages, combo item arrays).

    // Grid field-edit pipeline toasts.
    {"toast.tickets", "Issues", u8"Tickets"},
    {"toast.offline_error", "Offline Error", u8"Erreur hors ligne"},
    {"toast.offline_queue_failed", "Failed to queue offline field edit.",
     u8"Impossible de mettre en file la modification de champ hors ligne."},
    {"toast.apply_error", "Apply Error", u8"Erreur d'application"},
    {"toast.apply_queued_failed", "Failed to apply queued field edit.",
     u8"Impossible d'appliquer la modification de champ en file."},
    {"toast.field_edit_waits_for_key",
     "Not sent: the account of the API key has changed or is not known yet. It waits in the offline queue.",
     u8"Non envoyé : le compte de la clé API a changé ou n'est pas encore connu. L'envoi attend dans la file "
     u8"hors ligne."},
    {"toast.field_edit_will_sync", "Field edit will sync when Tracker is reachable.",
     u8"La modification du champ se synchronisera quand le suivi sera joignable."},
    {"toast.save_error", "Save Error", u8"Erreur d'enregistrement"},
    {"toast.apply_saved_failed", "Failed to apply saved field update.",
     u8"Impossible d'appliquer la mise à jour de champ enregistrée."},
    {"toast.save_field_failed", "Failed to save Tracker field update.",
     u8"Impossible d'enregistrer la mise à jour du champ dans le suivi."},

    // App-update check + modal (SmatchetUI_AppUpdate.cpp).
    {"toast.updates", "Updates", u8"Mises à jour"},
    {"updates.already_latest", "You are already on the latest release.", u8"Vous êtes déjà sur la dernière version."},
    {"updates.new_version", "New version found.", u8"Nouvelle version trouvée."},
    {"updates.downloading_installer", "Downloading installer...", u8"Téléchargement de l'installateur..."},
    {"updates.installer_launched", "Installer launched. Smatchet will close so the update can proceed.",
     u8"Installateur lancé. Smatchet va se fermer pour laisser la mise à jour se poursuivre."},
    {"updates.installer_launch_failed", "Failed to launch installer update.",
     u8"Impossible de lancer l'installateur de mise à jour."},
    {"window.update_available", "Update Available", u8"Mise à jour disponible"},
    {"updates.current_version", "Current version: %s", u8"Version actuelle : %s"},
    {"updates.latest_version", "Latest version:  %s", u8"Dernière version :  %s"},
    {"updates.release_tag", "Release tag: %s", u8"Tag de version : %s"},
    {"updates.open_release_page", "Open Release Page", u8"Ouvrir la page de la version"},
    // (The modal's "A newer Smatchet release…" line translates via the pre-existing
    // update.banner.short row — same English source; no second row needed.)
    {"updates.release_notes", "Release notes", u8"Notes de version"},
    {"updates.download_install", "Download and Install", u8"Télécharger et installer"},
    {"updates.skip_version", "Skip This Version", u8"Ignorer cette version"},
    {"updates.later", "Later", u8"Plus tard"},

    // User Info window toasts.
    {"toast.user_info", "User Info", u8"Infos utilisateur"},
    {"userinfo.no_issue_key", "No issue key to add.", u8"Aucune clé de ticket à ajouter."},
    {"userinfo.source_pane_gone", "Source pane is gone; cannot update its view query.",
     u8"Le panneau source a disparu ; impossible de mettre à jour la requête de sa vue."},
    {"userinfo.query_set", "View query set to %s.", u8"Requête de la vue définie sur %s."},
    {"userinfo.query_unsupported", "This view cannot be narrowed to %s.", u8"Cette vue ne peut pas être limitée à %s."},
    {"userinfo.view_unavailable", "Target view is unavailable; cannot update query.",
     u8"La vue cible est indisponible ; impossible de mettre à jour la requête."},

    // Views / layout toasts.
    {"toast.layout_not_restored", "Layout not restored", u8"Disposition non rétablie"},
    {"toast.layout_not_restored_body", "The app has changed between the desktop and the mobile layout since.",
     u8"L'application est passée de la disposition bureau à la disposition mobile, ou l'inverse, depuis."},
    {"prefs.appearance.cjk.none", "This system has none of the fonts for these characters.",
     u8"Ce système n'a aucune des polices pour ces caractères."},
    {"offline.conflict.mine_title", "Your edit (mine)", u8"Votre modification (mine)"},
    {"offline.conflict.theirs_title", "Server version (theirs)", u8"Version du serveur (theirs)"},
    {"toast.layout_reset", "Layout reset", u8"Disposition réinitialisée"},
    {"toast.layout_reset_body", "Undo brings your window arrangement back.",
     u8"Annuler rétablit la disposition de vos fenêtres."},
    {"toast.view_saved", "View saved", u8"Vue enregistrée"},
    {"toast.discarded_changes", "Discarded changes", u8"Modifications annulées"},
    {"toast.view_deleted", "View deleted", u8"Vue supprimée"},
    {"toast.reverted_layout", "Reverted query", u8"Requête rétablie"},

    // Bug report / Lua action / quick comment / bulk import toasts.
    {"toast.bug_report", "Bug report", u8"Rapport de bug"},
    {"bugreport.filed", "Filed %s", u8"Ticket %s créé"},
    {"bugreport.screenshot_failed", "The screenshot could not be taken — try again, or submit without a screenshot.",
     u8"La capture d'écran n'a pas pu être prise — réessayez, ou envoyez le rapport sans capture."},
    {"bugreport.screenshot_timeout", "Screenshot capture timed out — try again, or submit without a screenshot.",
     u8"La capture d'écran a pris trop de temps — réessayez, ou envoyez le rapport sans capture."},

    // Quick-create issue popup (docs/plans/quick-create-issue-unreal-context.md).
    // "Quick Create Issue" doubles as the window title (WindowTitleFromSource keys
    // on the English text).
    {"quickcreate.window_title", "Quick Create Issue", u8"Création rapide de ticket"},
    {"toast.quick_create", "Quick create", u8"Création rapide"},
    {"quickcreate.created", "Created %s", u8"%s créé"},
    {"quickcreate.queued_offline", "Offline detected; queued for replay.",
     u8"Hors ligne détecté ; mis en file d'attente."},
    {"quickcreate.project", "Project", u8"Projet"},
    {"quickcreate.type", "Type", u8"Type"},
    {"quickcreate.type_none", "(no issue types cached)", u8"(aucun type de ticket en cache)"},
    {"quickcreate.summary", "Summary", u8"Résumé"},
    {"quickcreate.description", "Description", u8"Description"},
    {"composer.template", "Template", u8"Modèle"},
    {"composer.template_filter", "Filter templates", u8"Filtrer les modèles"},
    {"composer.no_templates", "No templates", u8"Aucun modèle"},
    {"composer.no_templates_hint", "Add description templates in Preferences > Editing.",
     u8"Ajoutez des modèles de description dans Préférences > Édition."},
    {"composer.template_not_applied", "Template not applied", u8"Modèle non appliqué"},
    {"composer.template_too_long", "The template does not fit: the description is too long. Nothing was changed.",
     u8"Le modèle ne tient pas : la description est trop longue. Rien n'a été modifié."},
    {"composer.preview", "Preview", u8"Aperçu"},
    {"composer.edit", "Edit", u8"Modifier"},
    {"composer.preview_empty", "Nothing to preview yet.", u8"Rien à prévisualiser pour l'instant."},
    {"composer.markdown_hint", "Markdown: **bold** (Ctrl+B), *em* (Ctrl+I), # heading, - list, ```code```",
     u8"Markdown : **gras** (Ctrl+B), *italique* (Ctrl+I), # titre, - liste, ```code```"},
    {"keybindings.fixed.text_format", "Description and comment boxes: bold, italic",
     u8"Champs de description et de commentaire : gras, italique"},
    {"composer.people_searching", "Searching people...", u8"Recherche de personnes..."},
    {"composer.people_offline", "Offline: showing saved people.", u8"Hors ligne : personnes enregistrées uniquement."},
    {"composer.people_search_failed", "The people search failed. Only saved people are listed.",
     u8"La recherche de personnes a échoué. Seules les personnes enregistrées sont listées."},
    {"composer.people_offline_no_match", "Offline: no saved person matches.",
     u8"Hors ligne : aucune personne enregistrée ne correspond."},
    {"composer.people_not_saved", "Offline: the people list is not saved yet.",
     u8"Hors ligne : la liste des personnes n'est pas encore enregistrée."},
    {"composer.people_keep_typing", "Keep typing to search people.",
     u8"Continuez à taper pour rechercher des personnes."},
    {"composer.people_no_match", "No match.", u8"Aucun résultat."},
    {"composer.people_text_full", "The text is full: the mention does not fit.",
     u8"Le texte est plein : la mention ne tient pas."},
    {"quickcreate.context_generating", "(gathering context…)", u8"(collecte du contexte…)"},
    {"quickcreate.creating", "Creating…", u8"Création…"},
    {"quickcreate.refresh_context", "Refresh context", u8"Actualiser le contexte"},
    {"quickcreate.refresh_locked", "Description edited — refresh disabled.",
     u8"Description modifiée — actualisation désactivée."},
    {"quickcreate.full_flow_hint", "Fields beyond this popup are required — use \"+ New issue\" in the grid.",
     u8"Des champs hors de cette fenêtre sont requis — utilisez « + Nouveau ticket » dans la grille."},
    {"quickcreate.prefs.tabTitle", "Unreal", u8"Unreal"},
    {"quickcreate.prefs.intro",
     "The quick-create issue popup (%s) prefills its description with context from the running Unreal Engine "
     "session. Choose which items are included:",
     u8"La fenêtre de création rapide (%s) préremplit sa description avec le contexte de la session Unreal Engine "
     u8"en cours. Choisissez les éléments inclus :"},
    {"quickcreate.prefs.unbound", "unbound", u8"non assigné"},
    {"quickcreate.prefs.engine_version", "Engine version", u8"Version du moteur"},
    {"quickcreate.prefs.project", "Project name and directory", u8"Nom et répertoire du projet"},
    {"quickcreate.prefs.platform", "Platform, OS, and build configuration",
     u8"Plateforme, OS et configuration de build"},
    {"quickcreate.prefs.level", "Current level / map", u8"Niveau / carte actuel"},
    {"quickcreate.prefs.pie_state", "Play-in-editor (PIE) state", u8"État Play-in-editor (PIE)"},
    {"quickcreate.prefs.selected_actors", "Selected actors", u8"Acteurs sélectionnés"},
    {"quickcreate.prefs.log_tail", "Output Log tail", u8"Fin de l'Output Log"},
    {"quickcreate.prefs.log_lines", "Log lines", u8"Lignes de log"},
    {"quickcreate.prefs.note", "Items missing from the engine snapshot are skipped even when enabled.",
     u8"Les éléments absents de l'instantané du moteur sont ignorés même s'ils sont activés."},
    {"toast.lua_queued", "Queued: %s", u8"En file : %s"},
    {"comments.posting_to", "Posting to %s", u8"Publication sur %s"},
    {"comments.added_to", "Added to %s", u8"Ajouté à %s"},
    {"bulk.import_line_error", "Line %d: %s", u8"Ligne %d : %s"},
    {"toast.ai_prompt_from_lua", "AI prompt from Lua", u8"Invite IA depuis Lua"},
    {"toast.ai_prompt_from_lua_body", "A Lua script called ai.prompt — sending your AI context to %s.",
     u8"Un script Lua a appelé ai.prompt — envoi de votre contexte IA à %s."},

    // Grid header search box (one box per pane: key jump / query / title filter).
    {"toast.search", "Search", u8"Recherche"},
    {"gridsearch.no_active_view", "No active view to search — open a grid pane first.",
     u8"Aucune vue active à rechercher — ouvrez d'abord un panneau de grille."},
    {"gridsearch.other_site", "This link is to an issue on another site, not in this grid.",
     u8"Ce lien mène à un ticket d'un autre site, absent de cette grille."},
    {"gridsearch.apply_failed", "Could not apply the query.", u8"Impossible d'appliquer la requête."},
    {"gridsearch.mode.ticket_key", "Issue key — Enter opens this issue.", u8"Clé de ticket — Entrée ouvre ce ticket."},
    {"gridsearch.mode.jql", "Filter query — Enter replaces this view's query.",
     u8"Requête de filtre — Entrée remplace la requête de cette vue."},
    {"gridsearch.mode.title_search", "Title search — filters the loaded rows.",
     u8"Recherche par titre — filtre les lignes chargées."},
    {"gridsearch.hint", "Search issues: key, query, or title text",
     u8"Rechercher des tickets : clé, requête ou texte du titre"},
    {"quickcreate.discard_confirm", "Discard this issue? The summary and description you typed will be lost.",
     u8"Abandonner ce ticket ? Le résumé et la description saisis seront perdus."},
    {"quickcreate.discard_title", "Discard this issue?", u8"Abandonner ce ticket ?"},
    {"quickcreate.discard", "Discard", u8"Abandonner"},
    {"quickcreate.needs_summary_and_project", "Type a summary and pick a project to create the issue.",
     u8"Saisissez un résumé et choisissez un projet pour créer le ticket."},
    {"quickcreate.needs_summary", "Type a summary to create the issue.", u8"Saisissez un résumé pour créer le ticket."},
    {"quickcreate.needs_project", "Pick a project to create the issue.",
     u8"Choisissez un projet pour créer le ticket."},
    {"quickcreate.needs_own_tracker",
     "Go back to the grid this issue was started on, or move the issue to the active tracker.",
     u8"Revenez à la grille où ce ticket a été commencé, ou déplacez le ticket vers le tracker actif."},
    {"draft.still_creating", "The issue is still being created. The result will be shown here.",
     u8"Le ticket est encore en cours de création. Le résultat s'affichera ici."},
    {"draft.field_full", "This field is full. Longer text was cut.",
     u8"Ce champ est plein. Le texte plus long a été coupé."},
    {"newissue.create_failed", "The issue was not created: %s", u8"Le ticket n'a pas été créé : %s"},
    {"newissue.queue_failed", "The issue could not be saved to the offline queue: %s",
     u8"Le ticket n'a pas pu être enregistré dans la file hors ligne : %s"},
    {"newissue.text_kept", "+ New Issue brings your text back.", u8"+ New Issue restaure votre texte."},
    {"draft.other_site", "This issue is for %s. Go back to a grid of that tracker to create it.",
     u8"Ce ticket est destiné à %s. Revenez à une grille de ce tracker pour le créer."},
    {"draft.wait_for_create", "Wait until the issue being created is done.",
     u8"Attendez la fin de la création du ticket en cours."},
    {"draft.other_pane", "A new issue is open in another grid pane. Create or cancel it there first.",
     u8"Un nouveau ticket est ouvert dans un autre volet. Créez-le ou annulez-le d'abord là-bas."},
    {"quickcreate.other_tracker", "This issue was started for %s, but the active grid uses another tracker.",
     u8"Ce ticket a été commencé pour %s, mais la grille active utilise un autre tracker."},
    {"quickcreate.move_to_tracker", "Move to the active tracker", u8"Déplacer vers le tracker actif"},
    {"quickcreate.keep_editing", "Keep editing", u8"Continuer la saisie"},
    {"newissue.create_another", "Create another", u8"En créer un autre"},
    {"newissue.create_another_tooltip",
     "After Create, keep the form open for the next issue: the project, the type and the other fields stay, the "
     "summary and the description are emptied.",
     u8"Après la création, garder le formulaire ouvert pour le ticket suivant : le projet, le type et les autres "
     u8"champs restent, le résumé et la description sont vidés."},
    {"draft.create_tooltip", "Create the issue (Ctrl+Enter in any field)",
     u8"Créer le ticket (Ctrl+Entrée dans n'importe quel champ)"},
    {"draft.cancel_tooltip", "Discard the draft (Esc in any field)",
     u8"Abandonner le brouillon (Échap dans n'importe quel champ)"},
    {"gridsearch.recent_queries", "Recent queries", u8"Requêtes récentes"},
    {"gridsearch.close_matches", "No title has every word as typed: showing close matches",
     u8"Aucun titre ne contient tous les mots tels que saisis : correspondances proches affichées"},
    {"gridsearch.hint_keys", "Search issues: key, query (status = Done), or title text (Ctrl+F)",
     u8"Rechercher des tickets : clé, requête (status = Done) ou texte du titre (Ctrl+F)"},
    {"gridfacet.field.status", "Status", u8"Statut"},
    {"gridfacet.field.assignee", "Assignee", u8"Responsable"},
    {"gridfacet.field.labels", "Labels", u8"Étiquettes"},
    {"gridfacet.field.priority", "Priority", u8"Priorité"},
    {"gridfacet.field.issuetype", "Type", u8"Type"},
    {"gridfacet.field.component", "Component", u8"Composant"},
    {"gridfacet.field.fixversion", "Fix version", u8"Version corrective"},
    {"gridfacet.field.resolution", "Resolution", u8"Résolution"},
    {"gridfacet.field.reporter", "Reporter", u8"Rapporteur"},
    {"gridfacet.field.project", "Project", u8"Projet"},
    {"gridfacet.field.team", "Team", u8"Équipe"},
    {"gridfacet.chip", "%s: %s", u8"%s : %s"},
    {"gridfacet.chip_not", "%s is not: %s", u8"%s n'est pas : %s"},
    {"gridfacet.me_short", "me", u8"moi"},
    {"gridfacet.me", "Me (the signed-in user)", u8"Moi (l'utilisateur connecté)"},
    {"gridfacet.add", "+ Filter", u8"+ Filtre"},
    {"gridfacet.add_tooltip", "Add a condition to this view's query",
     u8"Ajouter une condition à la requête de cette vue"},
    {"gridfacet.remove", "Remove this condition (Delete)", u8"Retirer cette condition (Suppr)"},
    {"gridfacet.custom_query", "Custom query", u8"Requête personnalisée"},
    {"gridfacet.fixed_issues", "Fixed list of issues", u8"Liste fixe de tickets"},
    {"gridfacet.one_more", "1 more condition", u8"1 autre condition"},
    {"gridfacet.n_more", "%d more conditions", u8"%d autres conditions"},
    {"gridfacet.ignored_short", "Partly ignored", u8"En partie ignorée"},
    {"gridfacet.ignored", "This tracker will ignore part of the query: %s",
     u8"Ce tracker ignorera une partie de la requête : %s"},
    {"gridfacet.locked", "This query already has a condition on this field that the chips cannot edit",
     u8"Cette requête contient déjà sur ce champ une condition que les filtres ne peuvent pas modifier"},
    {"gridfacet.value_unsupported",
     "This tracker cannot read this value in a filter (a double quote, or a comma in a list)",
     u8"Ce tracker ne peut pas lire cette valeur dans un filtre (un guillemet, ou une virgule dans une liste)"},
    {"gridfacet.clear_all", "Clear all", u8"Tout effacer"},
    {"gridfacet.no_people", "No other people are known for this pane yet.",
     u8"Aucune autre personne n'est encore connue pour ce volet."},
    {"gridfacet.no_saved_values", "No saved values while the tracker is offline.",
     u8"Aucune valeur enregistrée tant que le tracker est hors ligne."},
    {"gridfacet.block.plane", "A Plane view query filters by issue key only, so it takes no filter conditions.",
     u8"Une requête de vue Plane ne filtre que par clé de ticket : elle n'accepte pas de condition de filtre."},
    {"gridfacet.block.no_view", "This pane's view is not loaded yet.",
     u8"La vue de ce volet n'est pas encore chargée."},
    {"gridfacet.block.fixed_issues", "This view lists fixed issues, so it takes no filter conditions.",
     u8"Cette vue liste des tickets fixes et n'accepte donc aucune condition de filtre."},
    {"gridfacet.block.custom",
     "This tracker would drop the parentheses a new condition needs around this query. Edit it in the search box.",
     u8"Ce tracker supprimerait les parenthèses qu'une nouvelle condition exige autour de cette requête. "
     u8"Modifiez-la dans la zone de recherche."},
    {"gridfacet.source_changed", "The view changed. Pick the filter again.",
     u8"La vue a changé. Choisissez à nouveau le filtre."},

    // UX critique pass 2 (UX_DESIGN_CRITIQUE.md §8) — confirmation guards, probe verdicts,
    // and feedback strings added by the pass-2 implementation.
    {"toast.new_issue", "New issue", u8"Nouveau ticket"},
    {"draft.cancel_title", "Discard draft?", u8"Abandonner le brouillon ?"},
    {"draft.cancel_discard", "Discard draft", u8"Abandonner le brouillon"},
    {"draft.cancel_confirm", "Discard this draft? Typed fields and staged attachments will be lost.",
     u8"Abandonner ce brouillon ? Les champs saisis et les pièces jointes préparées seront perdus."},
    {"draft.discarded_on_view_change", "The in-progress new-issue draft was discarded by the view change.",
     u8"Le brouillon de ticket en cours a été abandonné par le changement de vue."},
    {"draft.project.fetch_failed", "Couldn't load projects: %s", u8"Impossible de charger les projets : %s"},
    {"draft.project.none", "No projects found.", u8"Aucun projet trouvé."},
    {"draft.project.retry", "Retry", u8"Réessayer"},
    {"views.fields.catalog_failed", "Couldn't load the field catalog: %s",
     u8"Impossible de charger le catalogue de champs : %s"},
    {"views.fields.retry", "Retry", u8"Réessayer"},
    {"grid.pending.queued", "pending", u8"en attente"},
    {"grid.pending.not_sent", "not sent", u8"non envoyé"},
    {"grid.pending.queued_tip",
     "%d local change(s) to this issue are waiting to be sent to the tracker. The values shown are yours. See the "
     "Offline Queue panel.",
     u8"%d modification(s) locale(s) de ce ticket attendent d'être envoyées au tracker. Les valeurs affichées "
     u8"sont les vôtres. Voir le panneau File hors ligne."},
    {"grid.pending.not_sent_tip",
     "%d local change(s) to this issue will not be sent by themselves (failed, held for review or in conflict). Open "
     "the Offline Queue panel to retry, resolve or discard.",
     u8"%d modification(s) locale(s) de ce ticket ne partiront pas d'elles-mêmes (échec, en attente de revue ou "
     u8"en conflit). Ouvrez le panneau File hors ligne pour réessayer, résoudre ou abandonner."},
    {"grid.pending.cell_queued_tip",
     "This edit is waiting to be sent to the tracker; the value shown is yours. See the Offline Queue panel.",
     u8"Cette modification attend d'être envoyée au tracker ; la valeur affichée est la vôtre. Voir le "
     u8"panneau File hors ligne."},
    {"grid.pending.cell_not_sent_tip",
     "This edit was not sent and needs attention. Open the Offline Queue panel to retry, resolve or discard it.",
     u8"Cette modification n'a pas été envoyée et demande votre attention. Ouvrez le panneau File hors "
     u8"ligne pour réessayer, résoudre ou abandonner."},
    {"grid.catalog_loading", "Loading the field catalog for this grid \xE2\x80\x94 cells are read-only until it loads.",
     u8"Chargement du catalogue de champs de cette grille — les cellules sont en lecture seule jusqu'à son "
     u8"chargement."},
    {"grid.catalog_awaiting_backend",
     "Waiting for this grid's tracker connection \xE2\x80\x94 cells are read-only until its field catalog loads.",
     u8"En attente de la connexion au tracker de cette grille — les cellules sont en lecture seule jusqu'au "
     u8"chargement de son catalogue de champs."},
    {"grid.catalog_read_only",
     "Field catalog not loaded for this grid yet \xE2\x80\x94 cells are read-only until it loads.",
     u8"Catalogue de champs pas encore chargé pour cette grille — les cellules sont en lecture seule jusqu'à son "
     u8"chargement."},
    {"grid.catalog_unavailable", "Field catalog not available for this grid \xE2\x80\x94 cells are read-only.",
     u8"Catalogue de champs indisponible pour cette grille — les cellules sont en lecture seule."},
    {"grid.catalog_unresolved",
     "None of this view's fields are in this grid's field catalog \xE2\x80\x94 cells are read-only.",
     u8"Aucun champ de cette vue ne figure dans le catalogue de champs de cette grille — les cellules sont en "
     u8"lecture seule."},
    {"grid.catalog_retry", "Retry", u8"Réessayer"},
    {"grid.catalog_read_only_tip",
     "None of this view's %d field column(s) is in the field catalog this grid resolved, so no cell can be edited. "
     "Editing comes back once the catalog loads.",
     u8"Aucune des %d colonne(s) de champ de cette vue ne figure dans le catalogue de champs de cette grille : "
     u8"aucune cellule n'est modifiable. La modification revient une fois le catalogue chargé."},
    {"grid.catalog_unavailable_tip", "The field catalog could not be loaded, so no cell can be edited. Last error: %s",
     u8"Le catalogue de champs n'a pas pu être chargé : aucune cellule n'est modifiable. Dernière erreur : %s"},
    {"grid.catalog_unresolved_tip",
     "This grid's field catalog has none of this view's %d field column(s), so no cell can be edited.",
     u8"Le catalogue de champs de cette grille ne contient aucune des %d colonne(s) de champ de cette vue : "
     u8"aucune cellule n'est modifiable."},
    {"prefs.local_db.recreating", "Recreating the database...", u8"Recréation de la base de données..."},
    {"views.fields.loading_saved", "Loading saved fields...", u8"Chargement des champs enregistrés..."},
    {"comments.discard_confirm", "Discard the comment you're writing?",
     u8"Abandonner le commentaire en cours de rédaction ?"},
    {"grid.sort.add_rule", "+ Add Sort Rule", u8"+ Ajouter une règle de tri"},
    {"grid.sort.find_column", "Find column", u8"Chercher une colonne"},
    {"grid.sort.all_sorted", "Every column already sorts", u8"Toutes les colonnes trient déjà"},
    {"grid.header.sort_tip", "Click to sort. Shift+click adds a sort key.",
     u8"Cliquer pour trier. Maj+clic ajoute une clé de tri."},
    {"grid.sort.remove_key", "Remove this sort key", u8"Supprimer cette clé de tri"},
    {"grid.sort.story_group", "Parent group", u8"Grouper par parent"},
    {"grid.sort.story_group.tip", "Group children under their parent issue",
     u8"Regrouper les enfants sous leur story parente"},
    {"grid.sort.hide_parents", "Hide parent stories", u8"Masquer les stories parentes"},
    {"grid.sort.hide_parents.tip", "Hide parent stories (show only leaf tasks/bugs)",
     u8"Masquer les stories parentes (afficher seulement les tâches/bugs feuilles)"},
    {"grid.key.copy_link", "Copy link", u8"Copier le lien"},
    {"grid.key.copy_rows_csv", "Copy %d selected rows as CSV", u8"Copier les %d lignes sélectionnées en CSV"},
    {"grid.watch.menu", "Watch %s", u8"Suivre %s"},
    {"grid.watch.menu_queued", "Watch %s (queued)", u8"Suivre %s (en file)"},
    {"grid.watch.sent", "Watching", u8"Suivi activé"},
    {"grid.watch.queued", "Watch queued", u8"Suivi en file"},
    {"grid.watch.queued_body", "Saved offline; you will watch it when the tracker is reachable.",
     u8"Enregistré hors ligne ; le suivi sera activé quand le tracker sera joignable."},
    {"grid.watch.failed", "Watch failed", u8"Échec du suivi"},
    {"grid.bulk.menu_set", "Set %s for %d rows...", u8"Définir %s pour %d lignes..."},
    {"grid.bulk.title", "Set %s for %d rows", u8"Définir %s pour %d lignes"},
    {"grid.bulk.header", "%d rows · %s", u8"%d lignes · %s"},
    {"grid.bulk.mixed", "mixed (%d values)", u8"mixte (%d valeurs)"},
    {"grid.bulk.value_none", "(empty)", u8"(vide)"},
    {"grid.bulk.mode_replace", "Replace", u8"Remplacer"},
    {"grid.bulk.mode_add", "Add", u8"Ajouter"},
    {"grid.bulk.mode_remove", "Remove", u8"Retirer"},
    {"grid.bulk.apply", "Apply", u8"Appliquer"},
    {"grid.bulk.cancel", "Cancel", u8"Annuler"},
    {"grid.bulk.confirm_title", "Confirm bulk edit", u8"Confirmer la modification en masse"},
    {"grid.bulk.confirm_body", "Apply to %d rows? %d will be skipped.",
     u8"Appliquer à %d lignes ? %d seront ignorées."},
    {"grid.bulk.confirm_value", "Set %s to: %s", u8"Définir %s sur : %s"},
    {"grid.bulk.skip_summary", "%d rows will be skipped", u8"%d lignes seront ignorées"},
    {"grid.bulk.skip_more", "+ %d more", u8"+ %d de plus"},
    {"grid.bulk.toast_saved", "Saved:", u8"Enregistrées :"},
    {"grid.bulk.toast_queued", "Queued:", u8"En file d'attente :"},
    {"grid.bulk.toast_failed", "Failed:", u8"En échec :"},
    {"grid.bulk.toast_unconfirmed", "Not confirmed:", u8"Non confirmées :"},
    {"grid.bulk.toast_skipped", "Skipped:", u8"Ignorées :"},
    {"grid.bulk.no_common_status", "(no status that every selected row can move to)",
     u8"(aucun statut accessible à toutes les lignes sélectionnées)"},
    {"grid.bulk.skip_saving", "an earlier change is still being saved",
     u8"une modification précédente est encore en cours d'enregistrement"},
    {"grid.bulk.skip_gone", "no longer in this view", u8"n'est plus dans cette vue"},
    {"grid.bulk.skip_not_editable", "not editable on this issue", u8"non modifiable sur ce ticket"},
    {"grid.bulk.skip_unchanged", "already has this value", u8"a déjà cette valeur"},
    {"grid.bulk.skip_unresolved", "current value is not in this option list",
     u8"la valeur actuelle n'est pas dans cette liste d'options"},
    {"grid.bulk.skip_superseded", "replaced by a newer edit", u8"remplacée par une modification plus récente"},
    {"grid.bulk.fail_read_only", "read-only mode", u8"mode lecture seule"},
    {"grid.bulk.read_only", "Nothing was changed: the grid is read-only.",
     u8"Rien n'a été modifié : la grille est en lecture seule."},
    {"grid.bulk.nothing_to_change", "Nothing to change: %d skipped.", u8"Rien à modifier : %d ignorées."},
    {"grid.bulk.saving", "Saving %d rows...", u8"Enregistrement de %d lignes..."},
    {"grid.bulk.n_saved", "%d saved", u8"%d enregistrées"},
    {"grid.bulk.n_queued", "%d queued", u8"%d en file d'attente"},
    {"grid.bulk.n_failed", "%d failed", u8"%d en échec"},
    {"grid.bulk.n_unconfirmed", "%d not confirmed", u8"%d non confirmées"},
    {"grid.bulk.n_skipped", "%d skipped", u8"%d ignorées"},
    {"grid.bulk.done_title", "Bulk edit: %s", u8"Modification en masse : %s"},
    {"grid.bulk.job_id", "Job id: %s", u8"Numéro de tâche : %s"},
    {"grid.bulk.toast_title", "Bulk edit", u8"Modification en masse"},
    {"grid.bulk.confirm_cells", "Apply %d cells in %d columns? %d will be skipped.",
     u8"Appliquer à %d cellules dans %d colonnes ? %d seront ignorées."},
    {"grid.bulk.cells_skipped", "%d cells were skipped.", u8"%d cellules ont été ignorées."},
    {"grid.bulk.free_clear", "Clear", u8"Effacer"},
    {"grid.bulk.free_hint_number", "Number (empty clears)", u8"Nombre (vide = effacer)"},
    {"grid.bulk.free_hint_text", "Text (empty clears)", u8"Texte (vide = effacer)"},
    {"grid.bulk.free_invalid", "Not a valid value for this field.", u8"Valeur non valide pour ce champ."},
    {"grid.bulk.free_required", "This field can't be empty.", u8"Ce champ ne peut pas être vide."},
    {"grid.bulk.free_hint_number_required", "Number (required)", u8"Nombre (obligatoire)"},
    {"grid.bulk.free_hint_text_required", "Text (required)", u8"Texte (obligatoire)"},
    {"grid.paste.menu_paste", "Paste (Ctrl+V)", u8"Coller (Ctrl+V)"},
    {"grid.paste.menu_fill_down", "Fill down (Ctrl+D)", u8"Recopier vers le bas (Ctrl+D)"},
    {"grid.paste.fill_title", "Fill down", u8"Recopier vers le bas"},
    {"grid.paste.fill_need_range", "Select cells in at least two rows first.",
     u8"Sélectionnez d'abord des cellules sur au moins deux lignes."},
    {"grid.paste.title", "Paste", u8"Coller"},
    {"grid.paste.too_large", "The clipboard text is too large for the selected cells.",
     u8"Le texte du presse-papiers est trop volumineux pour les cellules sélectionnées."},
    {"grid.paste.empty", "The clipboard holds no text.", u8"Le presse-papiers ne contient pas de texte."},
    {"grid.saved_run.count", "%d field updates saved to Tracker.",
     u8"%d champs mis à jour et enregistrés dans le tracker."},
    {"grid.saved_run.undo_last", "Undo takes back the last one: %s, %s.",
     u8"Annuler ne concerne que la dernière : %s, %s."},
    {"grid.saved_run.undo_together", "Undo takes back everything the last action changed.",
     u8"Annuler reprend tout ce que la dernière action a modifié."},
    {"grid.saved_run.undo_step", "Undo takes back the last %d, made together.",
     u8"Annuler concerne les %d dernières, faites ensemble."},
    {"grid.readonly.preference", "Read-only: Read-Only Mode is on. Turn it off in the File menu or Preferences.",
     u8"Lecture seule : le mode lecture seule est activé. Désactivez-le dans le menu Fichier ou les Préférences."},
    {"grid.readonly.tracker_error", "Read-only until the tracker error shown above the grid is resolved.",
     u8"Lecture seule tant que l'erreur du tracker affichée au-dessus de la grille n'est pas résolue."},
    {"grid.readonly.no_field_info", "Read-only: this field's details are not loaded from the tracker.",
     u8"Lecture seule : les informations de ce champ ne sont pas chargées depuis le tracker."},
    {"grid.readonly.field", "Read-only: the tracker does not allow edits to this field.",
     u8"Lecture seule : le tracker n'autorise pas la modification de ce champ."},
    {"grid.readonly.no_editor", "This field cannot be edited in the grid.",
     u8"Ce champ n'est pas modifiable dans la grille."},
    {"grid.readonly.issue", "Read-only: the tracker does not let you change this field on this issue.",
     u8"Lecture seule : le tracker ne vous autorise pas à modifier ce champ sur ce ticket."},
    {"grid.undo.done_title", "Undone", u8"Annulé"},
    {"grid.undo.done_message", "The previous value was restored.", u8"La valeur précédente a été rétablie."},
    {"grid.undo.bulk_done_title", "Undone: %s", u8"Annulé : %s"},
    {"grid.undo.saving_title", "Still saving", u8"Enregistrement en cours"},
    {"grid.undo.saving_message", "Try again when the change has landed.",
     u8"Réessayez quand la modification sera enregistrée."},
    {"grid.undo.empty_title", "Nothing to undo", u8"Rien à annuler"},
    {"grid.undo.empty_message", "No grid edit to undo in this pane.", u8"Aucune modification de grille à annuler ici."},
    {"grid.undo.conflict_title", "Not undone", u8"Non annulé"},
    {"grid.undo.conflict_message", "The value changed since it was saved, so it was left as it is.",
     u8"La valeur a changé depuis son enregistrement, elle a donc été laissée telle quelle."},
    {"grid.undo.readonly_title", "Read-only mode", u8"Mode lecture seule"},
    {"grid.undo.readonly_message", "Nothing is written in read-only mode, so nothing was changed.",
     u8"Rien n'est écrit en mode lecture seule, rien n'a donc été modifié."},
    {"grid.undo.menu_one", "Undo %s on %s (Ctrl+Z)", u8"Annuler %s sur %s (Ctrl+Z)"},
    {"grid.undo.menu_group", "Undo %d changed cells (Ctrl+Z)", u8"Annuler %d cellules modifiées (Ctrl+Z)"},
    {"grid.undo.menu_many", "Undo %s on %d rows (Ctrl+Z)", u8"Annuler %s sur %d lignes (Ctrl+Z)"},
    {"grid.undo.menu_last_bulk", "Revert last bulk edit (%d rows)",
     u8"Annuler la dernière modification en masse (%d lignes)"},
    {"grid.undo.menu_last_bulk_one", "Revert last bulk edit (1 row)",
     u8"Annuler la dernière modification en masse (1 ligne)"},
    {"grid.redo.done_title", "Redone", u8"Rétabli"},
    {"grid.redo.done_message", "The change was applied again.", u8"La modification a été appliquée de nouveau."},
    {"grid.redo.bulk_done_title", "Redone: %s", u8"Rétabli : %s"},
    {"grid.redo.empty_title", "Nothing to redo", u8"Rien à rétablir"},
    {"grid.redo.empty_message", "No undone grid edit to redo in this pane.",
     u8"Aucune modification de grille annulée à rétablir ici."},
    {"grid.redo.conflict_title", "Not redone", u8"Non rétabli"},
    {"grid.clear.title", "Clear cells", u8"Effacer les cellules"},
    {"grid.clear.required", "A value is required, so these were kept: %s.",
     u8"Une valeur est obligatoire, ces champs ont été conservés : %s."},
    {"grid.bulk.confirm_no_undo", "Apply %d cells? %d will be skipped.\nCtrl+Z cannot restore %d of them.",
     u8"Appliquer à %d cellules ? %d seront ignorées.\nCtrl+Z ne pourra pas en rétablir %d."},
    {"cmdpalette.scope", "Showing %s commands only", u8"Affichage des commandes %s uniquement"},
    {"prefs.search.showing", "showing", u8"affichage"},
    {"prefs.search.no_match", "No settings match.", u8"Aucun paramètre ne correspond."},
    {"prefs.tracker.close_guard.body",
     "The Tracker settings have unsaved edits. Save & Sync applies them; closing without saving discards them.",
     u8"Les réglages de Suivi contiennent des modifications non enregistrées. Save & Sync les applique ; fermer sans "
     u8"enregistrer les abandonne."},
    {"prefs.mcp.close_guard.body",
     "The MCP section has unsaved edits. Save & Sync applies them; closing without saving discards them.",
     u8"La section MCP contient des modifications non enregistrées. Save & Sync les applique ; fermer sans "
     u8"enregistrer les abandonne."},
    {"prefs.close_guard.body",
     "The Tracker settings and the MCP section have unsaved edits. Save & Sync applies them; closing without "
     "saving discards them.",
     u8"Les réglages de Suivi et la section MCP contiennent des modifications non enregistrées. Save & Sync les "
     u8"applique ; fermer sans enregistrer les abandonne."},
    {"prefs.assistant.close_guard.body",
     "The Assistant settings have unsaved edits. Save & Sync applies them; closing without saving discards them.",
     u8"Les paramètres de l'assistant contiennent des modifications non enregistrées. Save & Sync les applique ; "
     u8"fermer sans enregistrer les abandonne."},
    {"prefs.close_guard.generic.body",
     "Preferences has unsaved edits. Save & Sync applies them; closing without saving discards them.",
     u8"Les préférences contiennent des modifications non enregistrées. Save & Sync les applique ; fermer sans "
     u8"enregistrer les abandonne."},
    {"prefs.save_sync.tooltip", "Save settings and sync issues (Ctrl+S).",
     u8"Enregistrer les paramètres et synchroniser les tickets (Ctrl+S)."},
    {"prefs.tracker.test.ok", "Connected - credentials verified.", u8"Connecté - identifiants vérifiés."},
    {"prefs.tracker.test.auth",
     "Reached the server, but sign-in failed: ", u8"Serveur atteint, mais l'authentification a échoué : "},
    {"prefs.tracker.test.transport", "Couldn't reach the server: ", u8"Impossible d'atteindre le serveur : "},
    {"prefs.tracker.test.unavailable", "Service unavailable.", u8"Service indisponible."},
    {"prefs.tracker.test.testing", "Testing...", u8"Test en cours..."},
    {"prefs.tracker.test.button", "Test connection", u8"Tester la connexion"},
    {"prefs.tracker.jira_extras.heading", "Additional Jira sites", u8"Sites Jira supplémentaires"},
    {"prefs.tracker.jira_extras.help", "Empty email or token inherit from the first Jira site.",
     u8"Un e-mail ou un jeton vide hérite du premier site Jira."},
    {"prefs.tracker.jira_extras.add", "Add Jira site", u8"Ajouter un site Jira"},
    {"prefs.tracker.jira_extras.remove", "Remove", u8"Supprimer"},
    {"prefs.tracker.jira_extras.email_hint", "optional — defaults to first site",
     u8"facultatif — hérite du premier site"},
    {"prefs.tracker.jira_extras.token_hint", "optional — defaults to first site",
     u8"facultatif — hérite du premier site"},
    {"tracker.setup.title", "Finish setting up your tracker", u8"Terminez la configuration de votre suivi"},
    {"tracker.setup.body",
     "1. Pick a backend.  2. Fill in the credentials below.  3. Press Test connection. Save & Sync unlocks the "
     "rest of the app once the connection is verified.",
     u8"1. Choisissez un service.  2. Renseignez les identifiants ci-dessous.  3. Appuyez sur Tester la connexion. "
     u8"« Enregistrer et synchroniser » déverrouille le reste de l'application une fois la connexion vérifiée."},
    {"keybindings.editor.needs_modifier", "Include Ctrl, Alt, or Win (Shift alone types text) - or an F-key alone.",
     u8"Incluez Ctrl, Alt ou Win (Maj seul saisit du texte) - ou une touche F seule."},
    {"keybindings.editor.resetConfirm",
     "Replace all %d shortcuts with the defaults? Custom bindings are lost immediately (shortcuts save "
     "automatically).",
     u8"Remplacer les %d raccourcis par les valeurs par défaut ? Les raccourcis personnalisés sont perdus "
     u8"immédiatement (les raccourcis s'enregistrent automatiquement)."},
    {"keybindings.editor.resetConfirmYes", "Reset to defaults", u8"Rétablir les valeurs par défaut"},
    {"offline.discard.done_title", "Discarded %d change(s)", u8"%d modification(s) abandonnée(s)"},
    {"offline.discard.done_body", "Undo puts them back.", u8"Annuler les rétablit."},
    {"offline.discard.kept_title", "Not discarded", u8"Non abandonné"},
    {"offline.discard.kept_body", "%d queued change(s) could not be discarded and are still queued.",
     u8"%d modification(s) en file n'ont pas pu être abandonnées et sont toujours en file."},
    {"offline.discard.undo_partial_title", "Not everything came back", u8"Tout n'a pas été rétabli"},
    {"offline.discard.gone_body", "%d change(s) had already left the queue: sent, or moved to the failed rows.",
     u8"%d modification(s) avaient déjà quitté la file : envoyées, ou déplacées vers les lignes en échec."},
    {"offline.discard.undo_failed_body",
     "%d change(s) could not be put back. They are in the failed rows; retry them there.",
     u8"%d modification(s) n'ont pas pu être remises. Elles sont dans les lignes en échec ; relancez-les depuis "
     u8"là."},
    {"statusbar.errors_one", "%d error", u8"%d erreur"},
    {"statusbar.errors_many", "%d errors", u8"%d erreurs"},
    {"statusbar.rows_one", "%d row", u8"%d ligne"},
    {"statusbar.rows_many", "%d rows", u8"%d lignes"},
    {"statusbar.rows_filtered_one", "%d of %d row", u8"%d sur %d ligne"},
    {"statusbar.rows_filtered_many", "%d of %d rows", u8"%d sur %d lignes"},
    {"statusbar.tip_no_rows",
     "UI font size and active theme — change them in the View menu.\n"
     "Frame-rate metrics live in the Performance window.",
     u8"Taille de police de l'interface et thème actif — modifiez-les dans le menu Affichage.\n"
     u8"Les mesures de fréquence d'images se trouvent dans la fenêtre Performances."},
    {"statusbar.rows_tip_filtered",
     "Rows the focused grid shows after its search, filter or hidden parents, of the grid's rows.\n"
     "UI font size and active theme — change them in the View menu.\n"
     "Frame-rate metrics live in the Performance window.",
     u8"Lignes affichées par la grille active après sa recherche, son filtre ou ses parents masqués, "
     u8"sur les lignes de la grille.\n"
     u8"Taille de police de l'interface et thème actif — modifiez-les dans le menu Affichage.\n"
     u8"Les mesures de fréquence d'images se trouvent dans la fenêtre Performances."},
    {"statusbar.rows_tip_loaded",
     "Loaded rows in the focused grid; nothing is narrowing them.\n"
     "UI font size and active theme — change them in the View menu.\n"
     "Frame-rate metrics live in the Performance window.",
     u8"Lignes chargées dans la grille active ; rien ne les restreint.\n"
     u8"Taille de police de l'interface et thème actif — modifiez-les dans le menu Affichage.\n"
     u8"Les mesures de fréquence d'images se trouvent dans la fenêtre Performances."},
    {"statusbar.conn.online.tip", "Connected and authenticated to the tracker backend.",
     u8"Connecté et authentifié auprès du backend de suivi."},
    {"statusbar.conn.auth_error.tip",
     "The backend is reachable but rejected the credentials or configuration.\n"
     "Check the API token and connection settings in Preferences > Tracker.",
     u8"Le backend est joignable mais a rejeté les identifiants ou la configuration.\n"
     u8"Vérifiez le jeton d'API et les paramètres de connexion dans Préférences > Suivi."},
    {"statusbar.conn.offline.tip",
     "No network route to the backend. Edits are queued locally and sync\n"
     "automatically when the connection returns.",
     u8"Aucune route réseau vers le backend. Les modifications sont mises en file localement et se\n"
     u8"synchronisent automatiquement au retour de la connexion."},
    {"statusbar.conn.unavailable.tip",
     "The backend service is temporarily unavailable. Smatchet keeps retrying\n"
     "automatically; queued edits sync once it recovers.",
     u8"Le service backend est temporairement indisponible. Smatchet réessaie\n"
     u8"automatiquement ; les modifications en file se synchronisent dès son retour."},
    {"statusbar.conn.unknown.tip", "Connectivity has not been probed yet.",
     u8"La connectivité n'a pas encore été testée."},
    {"panel.release_to_hide", "Release to hide the panel", u8"Relâchez pour masquer le panneau"},
    {"panel.drag_to_open", "Drag up to open the panel", u8"Faites glisser vers le haut pour ouvrir le panneau"},
    {"panel.drag_to_open_right", "Drag left to open the panel",
     u8"Faites glisser vers la gauche pour ouvrir le panneau"},
    {"panel.release_to_hide_side", "Release to hide the side panel", u8"Relâchez pour masquer le panneau latéral"},
    {"panel.drag_to_open_side", "Drag left to open the side panel",
     u8"Faites glisser vers la gauche pour ouvrir le panneau latéral"},
    {"toast.attachment.open", "Open attachment", u8"Ouvrir la pièce jointe"},
    {"attachment.open.url_fallback", "Download failed (%s) - opened \"%s\" in your browser instead.",
     u8"Téléchargement échoué (%s) - « %s » a été ouvert dans votre navigateur à la place."},
    {"attachment.open.failed", "Couldn't open \"%s\": %s", u8"Impossible d'ouvrir « %s » : %s"},
    {"attachment.open.unmarked",
     "\"%s\" could not be marked as a download, so opening it would skip the usual security warnings. Its folder is "
     "shown instead. Check the file before you open it.",
     u8"« %s » n'a pas pu être marqué comme téléchargé : l'ouvrir éviterait les avertissements de sécurité habituels. "
     u8"Son dossier est affiché à la place. Vérifiez le fichier avant de l'ouvrir."},
    {"attachment.open.revealed",
     "\"%s\" is not a type Smatchet opens directly, so its folder is shown instead. Check the file before you run it.",
     u8"« %s » n'est pas un type que Smatchet ouvre directement : son dossier est affiché à la place. "
     u8"Vérifiez le fichier avant de l'exécuter."},
    {"attachment.open.downloading", "Downloading \"%s\"...", u8"Téléchargement de « %s »..."},
    {"attachment.open.download_failed",
     "The download failed (%s), and the link could not be opened in your browser either.",
     u8"Le téléchargement a échoué (%s) et le lien n'a pas pu être ouvert dans votre navigateur non plus."},
    {"bugreport.preview_note",
     "Your description and these parts are sent as shown. Edit them to remove anything you don't want to share; a part "
     "you empty is left out.",
     u8"Votre description et ces parties sont envoyées telles quelles. Modifiez-les pour retirer ce que vous ne voulez "
     u8"pas partager ; une partie vidée n'est pas envoyée."},
    {"bugreport.also_sent",
     "Also sent: the version and system, the recent log and the recent change history. Open the preview to read or "
     "remove them.",
     u8"Sont aussi envoyés : la version et le système, le journal récent et l'historique récent des modifications. "
     u8"Ouvrez l'aperçu pour les lire ou les retirer."},
    {"bugreport.also_sent_crash",
     "Also sent: the version and system, the crash summary, the recent log and the recent change history. Open the "
     "preview to read or remove them.",
     u8"Sont aussi envoyés : la version et le système, le résumé du plantage, le journal récent et l'historique récent "
     u8"des modifications. Ouvrez l'aperçu pour les lire ou les retirer."},
    {"bugreport.title_line", "Title: %s", u8"Titre : %s"},
    {"bugreport.closing_line", "Your text leaves a block open. This line is added to end it: %s",
     u8"Votre texte laisse un bloc ouvert. Cette ligne est ajoutée pour le fermer : %s"},
    {"bugreport.attachment_note",
     "After sending, only a link to each attachment is added, or a note that it could not be uploaded.",
     u8"Après l'envoi, seul un lien vers chaque pièce jointe est ajouté, ou une note si elle n'a pas pu être envoyée."},
    {"bugreport.parts_failed",
     "The version, the log and the change history could not be collected. Only your description is sent.",
     u8"La version, le journal et l'historique des modifications n'ont pas pu être collectés. Seule votre description "
     u8"est envoyée."},
    {"bugreport.too_long", "The report is %s bytes too long. Shorten the description or a part in the preview.",
     u8"Le rapport est trop long de %s octets. Raccourcissez la description ou une partie dans l'aperçu."},
    {"bugreport.not_filed", "Not filed: %s", u8"Non créé : %s"},
    {"bugreport.may_have_arrived",
     "The answer was lost, so the report may have been filed. Look for it on GitHub before you send it again.",
     u8"La réponse a été perdue : le rapport a peut-être été créé. Cherchez-le sur GitHub avant de le renvoyer."},
    {"bulk.run_import.tooltip",
     "Creates new issues and updates existing keys. Rows with no field changes vs the cached ticket are "
     "skipped (no tracker call). Re-running only retries rows that failed — rows already created or "
     "skipped are never resubmitted. Update rows still fetching into cache wait until the load finishes "
     "so skips can apply.",
     u8"Crée de nouveaux tickets et met à jour les clés existantes. Les lignes sans changement de champ par "
     u8"rapport au ticket en cache sont ignorées (aucun appel au suivi). Relancer ne réessaie que les lignes "
     u8"en échec — les lignes déjà créées ou ignorées ne sont jamais renvoyées. Les lignes de mise à jour en "
     u8"cours de chargement attendent la fin du chargement pour que les exclusions s'appliquent."},
    {"bulk.stop.tooltip",
     "Stop submitting further rows. Rows already sent finish and keep their result; stopped rows can be "
     "re-run.",
     u8"Arrête l'envoi des lignes suivantes. Les lignes déjà envoyées se terminent et conservent leur "
     u8"résultat ; les lignes arrêtées peuvent être relancées."},

    // Command palette.
    {"cmdpalette.parameters", "Parameters:", u8"Paramètres :"},
    {"cmdpalette.run", "Run", u8"Exécuter"},
    {"cmdpalette.hint", "Type a command or search...", u8"Saisissez une commande ou recherchez..."},
    {"cmdpalette.destructive_hint", "Destructive — hold Shift and click, or press Shift+Enter",
     u8"Destructif — maintenez Maj et cliquez, ou appuyez sur Maj+Entrée"},
    {"cmdpalette.footer_hint", "Enter to run · Esc to close · Up/Down to navigate",
     u8"Entrée pour exécuter · Échap pour fermer · Haut/Bas pour naviguer"},
    {"cmdpalette.set_shortcut", "Set shortcut...", u8"Définir le raccourci..."},
    {"cmdpalette.run_failed", "Could not run: %s", u8"Exécution impossible : %s"},
    {"cmdpalette.users_none", "Nobody found.", u8"Aucun résultat."},
    {"cmdpalette.users_found", "%d found: %s", u8"%d résultat(s) : %s"},
    {"cmdpalette.preview_title", "Attachment preview", u8"Aperçu de la pièce jointe"},
    {"cmdpalette.preview_done", "Downloaded %s", u8"%s téléchargé"},
    {"cmdpalette.fields_refreshed", "%d fields loaded.", u8"%d champs chargés."},
    {"cmdpalette.update_available", "Version %s is available.", u8"La version %s est disponible."},
    {"cmdpalette.update_none", "No newer version.", u8"Aucune version plus récente."},
    {"cmdpalette.ai_title", "AI provider", u8"Fournisseur d'IA"},
    {"cmdpalette.ai_reachable", "%s answered.", u8"%s a répondu."},
    {"cmdpalette.offline_title", "Offline queue", u8"File hors ligne"},
    {"cmdpalette.offline_pending", "Queued: %d new issues, %d field edits.",
     u8"En attente : %d nouveaux tickets, %d modifications de champ."},
    {"cmdpalette.replay_nothing", "Nothing is queued.", u8"Rien n'est en attente."},
    {"cmdpalette.replay_no_tracker", "No tracker is connected.", u8"Aucun suivi n'est connect\u00e9."},
    {"cmdpalette.replay_read_only", "Read-only mode is enabled in Preferences.",
     u8"Le mode lecture seule est activ\u00e9 dans les pr\u00e9f\u00e9rences."},
    {"cmdpalette.replay_token", "The tracker site changed: enter its token in Preferences first.",
     u8"Le site du suivi a chang\u00e9 : saisissez d'abord son jeton dans les pr\u00e9f\u00e9rences."},
    {"cmdpalette.replay_held",
     "The queued changes belong to another tracker or account, wait for your review in the Offline Queue panel, or are "
     "open as a new-issue draft.",
     u8"Les modifications en attente concernent un autre suivi ou compte, attendent votre v\u00e9rification dans le "
     u8"panneau de la file hors ligne, ou sont ouvertes comme brouillon de ticket."},
    {"cmdpalette.replay_offline", "The tracker cannot be reached. The changes are sent once it answers.",
     u8"Le suivi est injoignable. Les modifications seront envoy\u00e9es d\u00e8s qu'il r\u00e9pondra."},
    {"cmdpalette.replay_no_cache", "The local database is not open.",
     u8"La base de donn\u00e9es locale n'est pas ouverte."},
    {"cmdpalette.offline_replay", "To send: %d new issues, %d field edits, %d other changes.",
     u8"À envoyer : %d nouveaux tickets, %d modifications de champ, %d autres changements."},
    {"cmdpalette.offline_prune_preview", "Would delete %d failed new issues and %d failed field edits.",
     u8"Supprimerait %d nouveaux tickets et %d modifications de champ en échec."},
    {"cmdpalette.offline_pruned", "Deleted %d failed new issues and %d failed field edits.",
     u8"%d nouveaux tickets et %d modifications de champ en échec supprimés."},
    {"cmdpalette.run_done", "Done: %s", u8"Terminé : %s"},
    {"cmdpalette.ticket_saved", "Saved: %s", u8"Enregistré : %s"},
    {"cmdpalette.ticket_partly_saved", "%s: some fields were not saved: %s",
     u8"%s : certains champs n'ont pas été enregistrés : %s"},
    {"cmdpalette.ticket_review", "%s: the tracker may have received it. Check the issue, then the Offline Queue panel.",
     u8"%s : le suivi l'a peut-être reçu. Vérifiez le ticket, puis le panneau File hors ligne."},
    {"toolbar.confirm_command.body", "This command can change or delete something and may not be undoable.",
     u8"Cette commande peut modifier ou supprimer quelque chose et n'est peut-être pas annulable."},
    {"toolbar.confirm_command.counts", "%d failed, %d queued, %d skipped",
     u8"%d en échec, %d en file d'attente, %d ignorés"},
    {"toolbar.confirm_command.queued", "Queued", u8"Mis en file d'attente"},
    {"toolbar.confirm_command.review", "Check whether it was done", u8"Vérifiez si c'est fait"},
    {"toolbar.confirm_command.review_body",
     "The tracker did not answer. Check the issue, then send or discard it in the Offline Queue panel.",
     u8"Le tracker n'a pas répondu. Vérifiez le ticket, puis envoyez ou abandonnez l'action dans le panneau de la "
     u8"file d'attente hors ligne."},
    {"toolbar.confirm_command.done", "Command finished", u8"Commande terminée"},
    {"toolbar.confirm_command.running", "Running command", u8"Commande en cours"},
    {"toolbar.confirm_command.title", "Run this command?", u8"Exécuter cette commande ?"},
    {"toolbar.confirm_command.run", "Run", u8"Exécuter"},
    {"cmdpalette.run_failed_unknown", "The command failed without an error message.",
     u8"La commande a échoué sans message d'erreur."},
    {"cmdpalette.destructive_blocked", "This command is destructive: press Shift+Enter, or Shift+click it, to run it.",
     u8"Cette commande est destructive : appuyez sur Maj+Entrée, ou Maj+clic, pour l'exécuter."},
    {"cmdpalette.footer_hint_empty", "Esc to close · change the search to see commands",
     u8"Échap pour fermer · modifiez la recherche pour voir des commandes"},
    {"cmdpalette.no_match", "No command matches \"%s\".", u8"Aucune commande ne correspond à « %s »."},
    {"cmdpalette.show_all", "Search all commands", u8"Rechercher dans toutes les commandes"},
    {"cmdpalette.recent", "Recent", u8"Récentes"},
    {"cmdpalette.all_commands", "All commands", u8"Toutes les commandes"},
    {"cmdpalette.arg_pick", "Pick a value", u8"Choisissez une valeur"},
    {"cmdpalette.arg_none", "(none)", u8"(aucune)"},
    {"cmdpalette.fill_in", "Fill in: %s", u8"À renseigner : %s"},
    {"cmdpalette.back", "Back", u8"Retour"},

    // Selectable text-run context menu ("Copy" reuses common.copy via the source map).
    {"selectable.select_all", "Select all", u8"Tout sélectionner"},

    // Notification Center window.
    {"window.notifications", "Notifications", u8"Notifications"},
    {"notifCenter.clear_all", "Clear all", u8"Tout effacer"},
    {"notifCenter.count_one", "%d notification", u8"%d notification"},
    {"notifCenter.count_many", "%d notifications", u8"%d notifications"},
    {"notifCenter.empty", "No notifications yet.", u8"Aucune notification pour le moment."},

    // Issues-that-left-a-view window.
    {"leftView.window", "Issues That Left Views###LeftViewHistory", u8"Tickets sortis des vues###LeftViewHistory"},
    {"leftView.menu", "Issues That Left Views", u8"Tickets sortis des vues"},
    {"leftView.empty", "No issue has left a view yet.", u8"Aucun ticket n'a encore quitté une vue."},
    {"leftView.empty_filter", "No row matches the filter.", u8"Aucune ligne ne correspond au filtre."},
    {"leftView.filter", "Filter", u8"Filtrer"},
    {"leftView.open_details", "Open details", u8"Ouvrir les détails"},
    {"leftView.open_browser", "Open in browser", u8"Ouvrir dans le navigateur"},
    {"leftView.copy_key", "Copy key", u8"Copier la clé"},
    {"leftView.copy_link", "Copy link", u8"Copier le lien"},
    {"leftView.dismiss", "Dismiss", u8"Retirer"},
    {"leftView.close_details", "Close details", u8"Fermer les détails"},
    {"leftView.retry", "Retry", u8"Réessayer"},
    {"leftView.col_left", "Left at", u8"Sorti le"},
    {"leftView.col_key", "Key", u8"Clé"},
    {"leftView.col_summary", "Summary", u8"Résumé"},
    {"leftView.col_view", "View", u8"Vue"},
    {"leftView.col_domain", "Domain", u8"Domaine"},
    {"leftView.col_reason", "Reason", u8"Raison"},
    {"leftView.col_by", "By", u8"Par"},
    {"leftView.between", "Left between %s and %s", u8"Sorti entre %s et %s"},
    {"leftView.count", "%d of %d", u8"%d sur %d"},
    {"leftView.not_connected", "Saved values: no open pane is connected to this tracker.",
     u8"Valeurs enregistrées : aucun panneau ouvert n'est connecté à ce suivi."},
    {"leftView.deleted_saved", "Saved values: deleted on the tracker.",
     u8"Valeurs enregistrées : supprimé sur le suivi."},

    // Icon picker modal (toolbar editor).
    {"iconPicker.title", "Pick Icon", u8"Choisir une icône"},
    {"iconPicker.search_hint", "Search icons...", u8"Rechercher des icônes..."},

    // Mobile shell (drawer, bottom nav, grid master/detail).
    {"mobile.page.tickets", "Tickets", u8"Tickets"},
    {"mobile.page.views", "Views", u8"Vues"},
    {"mobile.page.log", "Log", u8"Journal"},
    {"mobile.page.settings", "Settings", u8"Paramètres"},
    {"mobile.page.ai", "AI", u8"IA"},
    {"mobile.drawer.pages", "Pages", u8"Pages"},
    {"mobile.first_run.title", "Connect your tracker", u8"Connectez votre suivi"},
    {"mobile.first_run.blurb", "Smatchet shows your tickets in a fast grid. Sign in once and they appear here.",
     u8"Smatchet affiche vos tickets dans une grille rapide. Connectez-vous une fois et ils apparaissent ici."},
    {"mobile.first_run.step_backend", "1. Choose your tracker", u8"1. Choisissez votre suivi"},
    {"mobile.first_run.step_credentials", "2. Enter your sign-in details", u8"2. Saisissez vos identifiants"},
    {"mobile.first_run.step_connect", "3. Connect", u8"3. Connecter"},
    {"mobile.first_run.next",
     "Connect checks the sign-in, saves it on this device and loads your tickets. Nothing in your tracker is changed.",
     u8"Connecter vérifie les identifiants, les enregistre sur cet appareil et charge vos tickets. Rien n'est "
     u8"modifié dans votre suivi."},
    {"mobile.first_run.skip", "Look around first (read-only)", u8"Explorer d'abord (lecture seule)"},
    {"mobile.first_run.skip.toast_body", "Open Settings and choose Tracker when you are ready.",
     u8"Ouvrez Paramètres et choisissez Suivi quand vous serez prêt."},
    {"window.details", "Details", u8"Détails"},
    {"mobile.grid.no_pane", "No grid pane.", u8"Aucun panneau de grille."},
    {"mobile.grid.open_details", "Open details", u8"Ouvrir les détails"},
    {"mobile.new_issue.attach", "Attach...", u8"Joindre..."},
    {"mobile.grid.no_tickets", "No tickets loaded.", u8"Aucun ticket chargé."},
    {"mobile.grid.ticket_not_in_view", "Selected ticket is not in the current view.",
     u8"Le ticket sélectionné n'est pas dans la vue actuelle."},
    {"mobile.ai.not_built", "AI assistant is not built in this configuration.",
     u8"L'assistant IA n'est pas inclus dans cette configuration."},

    // Toolbar bar + right-click menus + "Customize Toolbar" editor.
    {"toolbar.command_not_found", "command not found", u8"commande introuvable"},
    {"toolbar.append_loading", "Loading tracker toolbar buttons...",
     u8"Chargement des boutons de barre d'outils du suivi..."},
    {"toolbar.menu.customize", "Customize Toolbar...", u8"Personnaliser la barre d'outils..."},
    {"toolbar.menu.hide", "Hide Toolbar", u8"Masquer la barre d'outils"},
    {"toolbar.menu.edit", "Edit...", u8"Modifier..."},
    {"toolbar.menu.move_left", "Move Left", u8"Déplacer à gauche"},
    {"toolbar.menu.move_right", "Move Right", u8"Déplacer à droite"},
    {"toolbar.menu.insert_separator", "Insert Separator", u8"Insérer un séparateur"},
    {"toolbar.editor.title", "Customize Toolbar", u8"Personnaliser la barre d'outils"},
    {"toolbar.editor.scope", "Scope:", u8"Portée :"},
    {"toolbar.editor.scope_global", "Global", u8"Globale"},
    {"toolbar.editor.scope_tracker", "Current tracker: %s", u8"Suivi actuel : %s"},
    {"toolbar.editor.scope_tracker_loading", "Current tracker: %s (loading...)", u8"Suivi actuel : %s (chargement...)"},
    {"toolbar.editor.scope_tracker_none", "Current tracker: (none)", u8"Suivi actuel : (aucun)"},
    {"toolbar.editor.scope_tracker_unreadable", "Current tracker: %s (saved buttons could not be read)",
     u8"Suivi actuel : %s (les boutons enregistrés n'ont pas pu être lus)"},
    {"toolbar.editor.scope_tracker_hint", "Appended for %s, shown after the global toolbar.",
     u8"Ajouté pour %s, affiché après la barre d'outils globale."},
    {"toolbar.editor.scope_global_hint", "Global toolbar, shown for every tracker.",
     u8"Barre d'outils globale, affichée pour tous les suivis."},
    {"toolbar.editor.add_command", "Add command", u8"Ajouter une commande"},
    {"toolbar.editor.add_lua", "Add Lua", u8"Ajouter du Lua"},
    {"toolbar.editor.add_separator", "Add separator", u8"Ajouter un séparateur"},
    {"toolbar.editor.duplicate", "Duplicate", u8"Dupliquer"},
    {"toolbar.editor.up", "Up", u8"Monter"},
    {"toolbar.editor.down", "Down", u8"Descendre"},
    {"toolbar.editor.delete_key_hint",
     "Also on the keyboard with the list focused: ui.list.remove (rebind it in Shortcuts)",
     u8"Aussi au clavier, la liste ayant le focus : ui.list.remove (modifiable dans Raccourcis)"},
    {"toolbar.editor.up_key_hint",
     "Also on the keyboard with the list focused: ui.list.move_up (rebind it in Shortcuts)",
     u8"Aussi au clavier, la liste ayant le focus : ui.list.move_up (modifiable dans Raccourcis)"},
    {"toolbar.editor.down_key_hint",
     "Also on the keyboard with the list focused: ui.list.move_down (rebind it in Shortcuts)",
     u8"Aussi au clavier, la liste ayant le focus : ui.list.move_down (modifiable dans Raccourcis)"},
    {"calendar.today", "Today", u8"Aujourd'hui"},
    {"calendar.tomorrow", "Tomorrow", u8"Demain"},
    {"calendar.in_a_week", "In a week", u8"Dans une semaine"},
    {"calendar.keys_hint", "T today, PageUp / PageDown a month, Shift a year, Home / End the month's first / last day",
     u8"T aujourd'hui, Page préc. / Page suiv. un mois, Maj une année, Début / Fin premier / dernier jour du mois"},
    {"annotate.remap.enter_adds_hint", "Enter in the last row's \"to\" field adds the next rule",
     u8"Entrée dans le champ « vers » de la dernière ligne ajoute la règle suivante"},
    {"toolbar.kind.command", "Command", u8"Commande"},
    {"toolbar.kind.lua", "Lua", u8"Lua"},
    {"toolbar.kind.separator", "Separator", u8"Séparateur"},
    {"toolbar.editor.kind", "Kind", u8"Type"},
    {"toolbar.editor.icon_name", "Icon name", u8"Nom de l'icône"},
    {"toolbar.editor.pick", "Pick...", u8"Choisir..."},
    {"toolbar.editor.tooltip", "Tooltip", u8"Infobulle"},
    {"toolbar.editor.command_id", "Command id", u8"Identifiant de commande"},
    {"toolbar.editor.pick_command", "Pick a command...", u8"Choisir une commande..."},
    {"toolbar.editor.filter_commands", "Filter commands...", u8"Filtrer les commandes..."},
    {"toolbar.editor.args_json", "Args (JSON)", u8"Arguments (JSON)"},
    {"toolbar.editor.lua_code", "Lua code", u8"Code Lua"},
    {"toolbar.editor.separator_hint", "Separator (no settings).", u8"Séparateur (aucun réglage)."},
    {"toolbar.editor.select_hint", "Select or add a button.", u8"Sélectionnez ou ajoutez un bouton."},
    {"toolbar.editor.visibility_hint", "Visibility follows the global scope.",
     u8"La visibilité suit la portée globale."},
    {"toolbar.editor.show_toolbar", "Show toolbar", u8"Afficher la barre d'outils"},

    // Preferences — storage mode, date format, UI mode (combo items + toasts).
    {"toast.storage", "Storage", u8"Stockage"},
    {"prefs.storage.portable", "Portable (next to runtime files)", u8"Portable (à côté des fichiers d'exécution)"},
    {"prefs.storage.shared", "Shared (OS user-data folder)", u8"Partagé (dossier utilisateur du système)"},
    {"prefs.storage.set_portable",
     "Storage mode set to Portable. Restart Smatchet for the new writable-files location to take effect.",
     u8"Mode de stockage défini sur Portable. Redémarrez Smatchet pour que le nouvel emplacement des fichiers "
     u8"inscriptibles prenne effet."},
    {"prefs.storage.set_shared",
     "Storage mode set to Shared. Restart Smatchet for the new writable-files location to take effect.",
     u8"Mode de stockage défini sur Partagé. Redémarrez Smatchet pour que le nouvel emplacement des fichiers "
     u8"inscriptibles prenne effet."},
    {"prefs.storage.marker_write_failed", "Could not write storage-mode marker file.",
     u8"Impossible d'écrire le fichier marqueur du mode de stockage."},
    {"prefs.storage.relaunch_failed", "Could not relaunch Smatchet — exit and restart manually.",
     u8"Impossible de relancer Smatchet — quittez et redémarrez manuellement."},
    {"prefs.uimode.desktop", "Desktop", u8"Bureau"},
    {"prefs.uimode.mobile", "Mobile", u8"Mobile"},
    {"prefs.uimode.auto", "Auto (by width)", u8"Auto (selon la largeur)"},
    {"prefs.touch.auto", "Auto (bigger targets once touched)", u8"Auto (cibles agrandies dès le premier toucher)"},
    {"prefs.touch.on", "On (always touch-sized)", u8"Activé (toujours dimensionné pour le tactile)"},
    {"prefs.touch.off", "Off (finger acts as a mouse)", u8"Désactivé (le doigt agit comme une souris)"},
    {"prefs.touch.heading", "Touchscreen", u8"Écran tactile"},
    {"prefs.touch.input_label", "Touch input", u8"Saisie tactile"},
    {"prefs.touch.input_help",
     "Finger gestures: drag to scroll, hold to open the context menu, tap to show a tooltip, double-tap to edit a "
     "cell. Off turns the gestures off.",
     u8"Gestes du doigt : faire glisser pour défiler, maintenir pour ouvrir le menu contextuel, toucher pour "
     u8"afficher une info-bulle, toucher deux fois pour modifier une cellule. Désactivé coupe les gestes."},
    {"prefs.touch.long_press_label", "Long-press delay", u8"Délai d'appui long"},
    {"prefs.touch.long_press_help", "How long to hold a finger still before the context menu opens.",
     u8"Durée pendant laquelle garder le doigt immobile avant l'ouverture du menu contextuel."},

    // Sync Audit window Action-filter items (the Result items reuse the pre-existing
    // audit.all / audit.success / audit.failure rows; "Comments" reuses comments.title).
    {"audit.creates", "Creates", u8"Créations"},
    {"audit.updates_transitions", "Updates/Transitions", u8"Mises à jour/Transitions"},
    {"audit.attachments", "Attachments", u8"Pièces jointes"},
    {"audit.offline", "Offline", u8"Hors ligne"},

    // Input UX Wave 1 strings (French added after the English fallbacks shipped).
    {"ai.cancel.tooltip", "Stop the reply (Esc)", u8"Arrêter la réponse (Échap)"},
    {"ai.composer.hint", "Ask about your tickets. Type / for commands.",
     u8"Posez une question sur vos tickets. Tapez / pour les commandes."},
    {"ai.composer.size", "%.1f of %d KB used", u8"%.1f Ko utilisés sur %d"},
    {"ai.dictation_kept.title", "Dictated text kept", u8"Texte dicté conservé"},
    {"ai.dictation_kept.body", "No field took the dictated text. It is in the Assistant's message box.",
     u8"Aucun champ n'a reçu le texte dicté. Il se trouve dans la zone de message de l'Assistant."},
    {"ai.queue.button", "Queue", u8"Mettre en attente"},
    {"ai.queue.button_tip", "Send it when the reply ends (Enter)",
     u8"L'envoyer quand la réponse est terminée (Entrée)"},
    {"ai.queue.waiting", "Queued: %s", u8"En attente : %s"},
    {"ai.queue.not_sent", "Not sent, the box is full: %s", u8"Non envoyé, la zone de saisie est pleine : %s"},
    {"ai.queue.cancel_tip", "Put the text back in the box", u8"Remettre le texte dans la zone de saisie"},
    {"ai.queue.discard_tip", "Discard this message", u8"Abandonner ce message"},
    {"ai.queue.discarded", "Message discarded", u8"Message abandonné"},
    {"ai.queue.full", "Only one message can wait. Cancel it, or wait for the reply.",
     u8"Un seul message peut attendre. Annulez-le ou attendez la réponse."},
    {"ai.auto_send.waiting", "Sending\xE2\x80\xA6 Esc to cancel", u8"Envoi… Échap pour annuler"},
    {"keybindings.fixed.assistant_recall", "Earlier or later message, in the empty box",
     u8"Message précédent ou suivant, dans la zone vide"},
    {"ai.slash.clear", "Clear the conversation", u8"Effacer la conversation"},
    {"ai.slash.clear_busy", "A reply is coming in. Stop it (Esc) or wait for it before clearing.",
     u8"Une réponse arrive. Arrêtez-la (Échap) ou attendez-la avant d'effacer."},
    {"ai.slash.clear_loading", "The saved conversation is still loading.",
     u8"La conversation enregistrée est encore en cours de chargement."},
    {"ai.slash.model", "Pick the model for this chat", u8"Choisir le modèle pour ce chat"},
    {"ai.slash.default_model", "Default model", u8"Modèle par défaut"},
    {"ai.slash.no_model", "No model matches", u8"Aucun modèle ne correspond"},
    {"comments.post_shortcut_hint", "Ctrl+Enter to post", u8"Ctrl+Entrée pour publier"},
    {"keybindings.bad_args.body_fix",
     "The args for \"%s\" are not a valid JSON object. Clear the shortcut in Preferences, under Shortcuts.",
     u8"Les arguments de \"%s\" ne sont pas un objet JSON valide. Effacez le raccourci dans Préférences, sous "
     u8"Raccourcis."},
    {"keybindings.bad_args.title", "Shortcut not run", u8"Raccourci non exécuté"},
    {"longtext.too_long",
     "This change does not fit, so it was not made: this editor holds up to 64 KB of text. Shorten the text first, "
     "or edit it in the tracker.",
     u8"Cette modification ne tient pas et n'a pas été faite : cet éditeur accepte 64 Ko de texte au plus. "
     u8"Raccourcissez d'abord le texte, ou modifiez-le dans le tracker."},
    {"longtext.dictation_cut.title", "Dictated text cut short", u8"Texte dicté tronqué"},
    {"longtext.dictation_cut.body", "The text has reached the editor's size limit.",
     u8"Le texte a atteint la taille maximale de l'éditeur."},
    {"longtext.discard_confirm.body", "You have unsaved changes in this field. Discard them?",
     u8"Ce champ contient des modifications non enregistrées. Les abandonner ?"},
    {"longtext.discard_confirm.discard", "Discard changes", u8"Abandonner les modifications"},
    {"longtext.discard_confirm.keep", "Keep editing", u8"Continuer la saisie"},
    {"offline.conflict.draft_restored", "This is what you typed here before you cancelled.",
     u8"Voici ce que vous aviez saisi ici avant d'annuler."},
    {"offline.conflict.keys_scalar", "Enter saves. Esc leaves the field and keeps what you typed.",
     u8"Entrée enregistre. Échap quitte le champ et conserve votre saisie."},
    {"offline.conflict.keys_text", "Ctrl+Enter saves. Esc leaves the text box and keeps what you typed.",
     u8"Ctrl+Entrée enregistre. Échap quitte la zone de texte et conserve votre saisie."},
    {"offline.conflict.use_mine", "Use Mine", u8"Utiliser le mien"},
    {"offline.conflict.use_theirs", "Use Theirs", u8"Utiliser le leur"},
    {"offline.conflict.start_over", "Start over", u8"Recommencer"},
    {"offline.conflict.cancel_drops_text",
     "This text is too long to keep for later. Save it, or press Cancel again to close without it.",
     u8"Ce texte est trop long pour être gardé. Enregistrez-le, ou appuyez encore sur Annuler pour fermer sans lui."},
    {"offline.conflict.draft_too_long", "What you typed was too long to keep.",
     u8"Votre saisie était trop longue pour être gardée."},
    {"offline.conflict.keep_both", "Keep both", u8"Garder les deux"},
    {"offline.conflict.copy_side", "Copy to resolved", u8"Copier dans le texte résolu"},
    {"offline.conflict.copy_side_tip", "Replaces the text in the box below with this version. Nothing is saved yet.",
     u8"Remplace le texte du champ ci-dessous par cette version. Rien n'est encore enregistré."},
    {"offline.conflict.undo_copy", "Undo copy", u8"Annuler la copie"},
    {"offline.conflict.original_text", "Original text:", u8"Texte d'origine :"},
    {"offline.conflict.diff_original",
     "Marked against the text both edits started from: + added, ~ changed, - removed.",
     u8"Comparé au texte de départ des deux modifications : + ajouté, ~ modifié, - supprimé."},
    {"offline.conflict.diff_other", "Marked against the other version: + added, ~ changed, - removed.",
     u8"Comparé à l'autre version : + ajouté, ~ modifié, - supprimé."},
    {"offline.conflict.diff_too_large", "These versions differ too much to mark every changed line.",
     u8"Ces versions diffèrent trop pour marquer chaque ligne modifiée."},
    {"offline.conflict.markers_left",
     "Remove the marker lines (<<<<<<<, ======= and >>>>>>>) before saving, or press Keep both.",
     u8"Retirez les lignes de marqueurs (<<<<<<<, ======= et >>>>>>>) avant d'enregistrer, ou appuyez sur Garder les "
     u8"deux."},
    {"plandoc.drop.mixed.body", "Opened %d of %d files. The rest are not .md or .markdown files.",
     u8"%d fichier(s) sur %d ouvert(s). Les autres ne sont pas des fichiers .md ou .markdown."},
    {"plandoc.drop.mixed.title", "Some files not opened", u8"Certains fichiers non ouverts"},
    {"plandoc.drop.mixed.waiting", "%d of %d files are in Plan Docs. The rest are not .md or .markdown files.",
     u8"%d fichiers sur %d sont dans Plan Docs. Les autres ne sont ni .md ni .markdown."},
    {"plandoc.drop.unreadable.body", "Couldn't read %s. It may have moved, or another program has it locked.",
     u8"Impossible de lire %s. Le fichier a peut-être été déplacé, ou un autre programme le verrouille."},
    {"plandoc.drop.unreadable.title", "File not opened", u8"Fichier non ouvert"},
    {"plandoc.drop.waiting.body", "%s is in Plan Docs. Click here to open it.",
     u8"%s est dans Plan Docs. Cliquez ici pour l'ouvrir."},
    {"plandoc.drop.waiting.title", "File ready to read", u8"Fichier prêt à lire"},
    {"plandoc.drop.rejected.many", "None of the %d files were opened: only .md and .markdown files open here.",
     u8"Aucun des %d fichiers n'a été ouvert : seuls les fichiers .md et .markdown s'ouvrent ici."},
    {"plandoc.drop.rejected.one", "Only .md and .markdown files open here.",
     u8"Seuls les fichiers .md et .markdown s'ouvrent ici."},
    {"plandoc.drop.rejected.title", "File not opened", u8"Fichier non ouvert"},
    {"plandoc.none", "No plan docs found under docs/plans or docs/adr.",
     u8"Aucun document trouvé sous docs/plans ou docs/adr."},
    {"tabs.only_one.body", "This is the only tab.", u8"C'est le seul onglet."},
    {"tabs.only_one.title", "Tab not closed", u8"Onglet non fermé"},
    {"toolbar.bad_args.body", "Its args are not a valid JSON object. Fix them in Customize Toolbar.",
     u8"Ses arguments ne sont pas un objet JSON valide. Corrigez-les dans Personnaliser la barre d'outils."},
    {"toolbar.bad_args.title", "Toolbar button not run", u8"Bouton de barre d'outils non exécuté"},
    {"toolbar.editor.args_invalid",
     "Not valid JSON. Use double quotes and no trailing comma, for example {\"key\": 1}.",
     u8"JSON non valide. Utilisez des guillemets doubles et pas de virgule finale, par exemple {\"key\": 1}."},
    {"toolbar.editor.args_not_object", "Args must be a JSON object, for example {\"key\": 1}.",
     u8"Les arguments doivent être un objet JSON, par exemple {\"key\": 1}."},
    {"toolbar.editor.args_too_big", "Args are too large or too deeply nested.",
     u8"Les arguments sont trop volumineux ou trop imbriqués."},
    {"toolbar.editor.no_command_match", "No matching commands.", u8"Aucune commande correspondante."},
    {"toolbar.editor.args_taken", "Takes: %s", u8"Accepte : %s"},
    {"toolbar.editor.new_button", "New button", u8"Nouveau bouton"},
    {"toolbar.editor.new_lua_button", "New Lua button", u8"Nouveau bouton Lua"},
    {"toolbar.editor.no_args", "This command takes no args.", u8"Cette commande n'accepte aucun argument."},
    {"toolbar.editor.undo_delete", "Undo delete", u8"Annuler la suppression"},
    {"toolbar.editor.unknown_command", "No command has this id, so the button will not work.",
     u8"Aucune commande n'a cet identifiant : le bouton ne fonctionnera pas."},
    {"toolbar.editor.row_bad_args", "(args not valid)", u8"(arguments non valides)"},
    {"toolbar.editor.save_blocked_args_row", "Row %d (%s) has args that are not a valid JSON object. Fix them to save.",
     u8"La ligne %d (%s) a des arguments qui ne sont pas un objet JSON valide. Corrigez-les pour enregistrer."},
    {"toolbar.editor.save_blocked_args_other_scope",
     "In the other scope, row %d (%s) has args that are not a valid JSON object. Fix them to save.",
     u8"Dans l'autre portée, la ligne %d (%s) a des arguments qui ne sont pas un objet JSON valide. "
     u8"Corrigez-les pour enregistrer."},
    {"toolbar.menu.set_shortcut_bad_args", "Fix this button's args in Customize Toolbar first.",
     u8"Corrigez d'abord les arguments de ce bouton dans Personnaliser la barre d'outils."},
    {"whisper.fail.busy.body",
     "The previous clip is still being transcribed, so this one was dropped. Try again when it finishes.",
     u8"L'extrait précédent est encore en cours de transcription, celui-ci a donc été ignoré. Réessayez quand il sera "
     u8"terminé."},
    {"whisper.fail.busy.title", "Still transcribing", u8"Transcription en cours"},
    {"whisper.fail.capture.body",
     "Smatchet could not open the microphone. Check that one is connected and that Windows lets apps use it (Settings "
     "> Privacy > Microphone).",
     u8"Smatchet n'a pas pu ouvrir le micro. Vérifiez qu'un micro est branché et que Windows autorise les applications "
     u8"à l'utiliser (Paramètres > Confidentialité > Microphone)."},
    {"whisper.fail.capture.title", "Microphone unavailable", u8"Micro indisponible"},
    {"whisper.fail.clip_limit.body", "The clip reached the maximum length. Press the dictation key to go on.",
     u8"L'enregistrement a atteint la durée maximale. Appuyez sur la touche de dictée pour continuer."},
    {"whisper.fail.clip_limit.title", "Recording stopped", u8"Enregistrement arrêté"},
    {"whisper.fail.consent_off.body",
     "Turn on \"Enable voice dictation\" in Preferences > AI & Voice. If it is already on, finish the dictation setup "
     "there.",
     u8"Activez \"Activer la dictée vocale\" dans Préférences > IA et voix. S'il est déjà activé, terminez la "
     u8"configuration de la dictée à cet endroit."},
    {"whisper.fail.consent_off.title", "Dictation is off", u8"La dictée est désactivée"},
    {"whisper.fail.key_rejected.body", "The speech service rejected the API key. Check it in Preferences > AI & Voice.",
     u8"Le service vocal a refusé la clé API. Vérifiez-la dans Préférences > IA et voix."},
    {"whisper.fail.key_rejected.title", "API key rejected", u8"Clé API refusée"},
    {"whisper.fail.local_model.body",
     "The local Whisper model could not be loaded. Download it again in Preferences > AI & Voice, or switch the mode "
     "to Cloud.",
     u8"Le modèle Whisper local n'a pas pu être chargé. Téléchargez-le à nouveau dans Préférences > IA et voix, ou "
     u8"passez en mode Cloud."},
    {"whisper.fail.local_model.title", "Local model unavailable", u8"Modèle local indisponible"},
    {"whisper.fail.network.body", "Check your connection, or install a local model to dictate offline.",
     u8"Vérifiez votre connexion, ou installez un modèle local pour dicter hors ligne."},
    {"whisper.fail.network.title", "Can't reach the speech service", u8"Service vocal injoignable"},
    {"whisper.fail.no_key.body", "Add an OpenAI API key in Preferences > AI & Voice, or install a local model.",
     u8"Ajoutez une clé API OpenAI dans Préférences > IA et voix, ou installez un modèle local."},
    {"whisper.fail.no_key.title", "No speech API key", u8"Aucune clé API vocale"},
    {"whisper.fail.no_speech.body", "No speech was heard. Speak closer to the microphone and try again.",
     u8"Aucune parole n'a été entendue. Parlez plus près du micro et réessayez."},
    {"whisper.fail.no_speech.title", "Didn't catch that", u8"Rien entendu"},
    {"whisper.fail.other.body", "Dictation could not finish. The log has the details.",
     u8"La dictée n'a pas pu aboutir. Le journal contient les détails."},
    {"whisper.fail.other.title", "Dictation failed", u8"Échec de la dictée"},
    {"whisper.fail.rate_limited.body", "The rate limit was reached. Wait a moment and try again.",
     u8"La limite de requêtes est atteinte. Patientez un instant et réessayez."},
    {"whisper.fail.rate_limited.title", "Speech service busy", u8"Service vocal saturé"},
    {"whisper.fail.service.body", "The speech service returned an error. Try again; the log has the details.",
     u8"Le service vocal a renvoyé une erreur. Réessayez ; le journal contient les détails."},
    {"whisper.fail.service.title", "Transcription failed", u8"Échec de la transcription"},
    {"whisper.fail.too_short.body", "Hold the dictation key while you speak, then release it.",
     u8"Maintenez la touche de dictée pendant que vous parlez, puis relâchez-la."},
    {"whisper.fail.too_short.title", "Too short to transcribe", u8"Trop court pour être transcrit"},
    {"worklog.keys_hint", "Ctrl+Enter to save \xC2\xB7 Esc to cancel",
     u8"Ctrl+Entrée pour enregistrer · Échap pour annuler"},
    {"worklog.save_shortcut_tooltip", "Ctrl+Enter saves from any field. Enter saves from Time spent.",
     u8"Ctrl+Entrée enregistre depuis n'importe quel champ. Entrée enregistre depuis Temps passé."},
    {"parse.duration.unknown_unit", "\"%s\" is not a time unit. Use w, d, h or m, like 1h 30m.",
     u8"« %s » n'est pas une unité de temps. Utilisez w, d, h ou m, par exemple 1h 30m."},
    {"parse.duration.missing_unit", "%s needs a unit. Add w, d, h or m, like %sh.",
     u8"%s a besoin d'une unité. Ajoutez w, d, h ou m, par exemple %sh."},
    {"parse.duration.unexpected_text", "\"%s\" is not part of a duration. Use numbers with w, d, h or m, like 2d 4h.",
     u8"« %s » ne fait pas partie d'une durée. Utilisez des nombres avec w, d, h ou m, par exemple 2d 4h."},
    {"parse.duration.negative", "A duration cannot be negative. Remove the minus sign.",
     u8"Une durée ne peut pas être négative. Retirez le signe moins."},
    {"parse.duration.bare_decimal", "%s has a decimal but no unit. Add h or d, like %sh.",
     u8"%s a une décimale mais pas d'unité. Ajoutez h ou d, par exemple %sh."},
    {"parse.duration.bad_clock", "%s is not hours:minutes. Use two minute digits up to 59, like 1:30.",
     u8"%s n'est pas au format heures:minutes. Utilisez deux chiffres de minutes jusqu'à 59, par exemple 1:30."},
    {"parse.duration.too_long", "That duration is too long. Use 10000 weeks or less.",
     u8"Cette durée est trop longue. Utilisez 10000 semaines au maximum."},
    {"parse.duration.required_positive", "Enter a time above zero, like 30m or 1h 30m.",
     u8"Saisissez une durée supérieure à zéro, par exemple 30m ou 1h 30m."},
    {"parse.date.unrecognised", "Cannot read \"%s\" as a date. Try 2026-11-20, 11/20, tomorrow, fri or +3d.",
     u8"Impossible de lire « %s » comme une date. Essayez 2026-11-20, 11/20, tomorrow, fri ou +3d."},
    {"parse.date.no_such_day", "%s is not a day on the calendar. Check the day and the month.",
     u8"%s n'est pas un jour du calendrier. Vérifiez le jour et le mois."},
    {"parse.date.year_range", "%s is outside the years 1900 to 3000. Check the year.",
     u8"%s est en dehors des années 1900 à 3000. Vérifiez l'année."},
    {"parse.time.missing", "Type a time, like 14:30 or 2:30 pm.", u8"Saisissez une heure, par exemple 14:30."},
    {"parse.time.unrecognised", "Cannot read \"%s\" as a time. Try 14:30, 2:30 pm or 9.",
     u8"Impossible de lire « %s » comme une heure. Essayez 14:30, 14h30 ou 9."},
    {"parse.time.out_of_range", "%s is not a time on the clock. Use 0 to 23 hours, or 1 to 12 with am or pm.",
     u8"%s n'est pas une heure valide. Utilisez 0 à 23 heures, ou 1 à 12 avec am ou pm."},
    {"parse.issue.no_key_in_url", "That link has no issue key in it. Paste the issue's own link, or its key.",
     u8"Ce lien ne contient aucune clé de ticket. Collez le lien du ticket lui-même, ou sa clé."},
    {"parse.issue.not_a_key", "\"%s\" is not an issue key. Use a key like PROJ-123, or paste the issue link.",
     u8"« %s » n'est pas une clé de ticket. Utilisez une clé comme PROJ-123, ou collez le lien du ticket."},
    {"parse.site.has_spaces", "This has a space in it. Remove the spaces.",
     u8"Il y a une espace ici. Retirez les espaces."},
    {"parse.site.not_http", "\"%s://\" is not supported. Use https, or just the host name.",
     u8"« %s:// » n'est pas pris en charge. Utilisez https, ou seulement le nom d'hôte."},
    {"parse.site.no_host", "Cannot find a host name here. Use a name like acme.atlassian.net.",
     u8"Aucun nom d'hôte trouvé ici. Utilisez un nom comme acme.atlassian.net."},
    {"parse.site.owner_repo", "\"%s\" is not an owner or owner/repo. Use letters, digits, - and _.",
     u8"« %s » n'est ni un propriétaire ni propriétaire/dépôt. Utilisez des lettres, des chiffres, - et _."},
    {"parse.path.is_folder", "This is a folder. Add the program's file name at the end.",
     u8"Ceci est un dossier. Ajoutez le nom du fichier du programme à la fin."},
    {"parse.path.line_break", "This has a line break in it. Paste the path on one line.",
     u8"Il y a un saut de ligne ici. Collez le chemin sur une seule ligne."},
    {"parse.url.missing_scheme", "\"%s\" needs https:// at the start.", u8"« %s » doit commencer par https://."},
    {"parse.url.unsupported_scheme", "\"%s://\" cannot be opened. Use an https:// or http:// link.",
     u8"« %s:// » ne peut pas être ouvert. Utilisez un lien https:// ou http://."},
    {"parse.query.open_paren", "This ( has no closing ). Add ) or remove the (.",
     u8"Cette ( n'a pas de ) de fermeture. Ajoutez ) ou retirez la (."},
    {"parse.query.close_paren", "This ) has no opening (. Add ( or remove the ).",
     u8"Cette ) n'a pas de ( d'ouverture. Ajoutez ( ou retirez la )."},
    {"parse.query.open_quote", "This %s quote is never closed. Add the closing %s.",
     u8"Ce guillemet %s n'est jamais fermé. Ajoutez le %s de fermeture."},
    {"parse.query.dangling", "The query ends on %s. Add what it should compare to, or remove it.",
     u8"La requête se termine par %s. Ajoutez ce qu'il faut comparer, ou retirez-le."},
    {"parse.query.unknown_field",
     "\"%s\" is not a field this tracker lists. Check the spelling, or pick one from the suggestions.",
     u8"« %s » n'est pas un champ de ce tracker. Vérifiez l'orthographe, ou choisissez-en un dans les suggestions."},
    {"parse.query.rejected_by_tracker", "The tracker did not run this query: %s.",
     u8"Le tracker n'a pas exécuté cette requête : %s."},
    {"parse.query.fixed_list",
     "This view lists fixed issues, so its query cannot be changed. With this text the view will show nothing.",
     u8"Cette vue liste des tickets fixes, sa requête ne peut donc pas être modifiée. Avec ce texte, la vue "
     u8"n'affichera rien."},
    {"parse.query.clauses_dropped", "This tracker will ignore part of the query: %s.",
     u8"Ce tracker ignorera une partie de la requête : %s."},
    {"parse.conflict.sprint", "That sprint was not found, or several have that name. Enter a sprint's name or its id.",
     u8"Ce sprint est introuvable, ou plusieurs portent ce nom. Saisissez le nom du sprint ou son identifiant."},
    {"parse.conflict.estimate", "That estimate cannot be used. Enter a time like 3d or 2h 30m.",
     u8"Cette estimation est inutilisable. Saisissez une durée comme 3d ou 2h 30m."},
    {"parse.conflict.generic",
     "That value cannot be used for this field. Enter one of the field's own values, or its id if several share that "
     "name.",
     u8"Cette valeur est inutilisable pour ce champ. Saisissez l'une des valeurs du champ, ou son identifiant si "
     u8"plusieurs portent ce nom."},
    {"field_editor.duration_not_saved", "Time not saved", u8"Durée non enregistrée"},
    {"worklog.recent", "Recent:", u8"Récents :"},
    {"input.text_limit_title", "Text limit reached", u8"Limite de texte atteinte"},
    {"input.text_limit_message", "This field takes up to %d characters. The rest was left out.",
     u8"Ce champ accepte jusqu'à %d caractères. Le reste n'a pas été ajouté."},
    {"worklog.duration_hint", "Examples: 1h 30m, 1.5h, 90m, 2d (d=8h, w=5d)",
     u8"Exemples : 1h 30m, 1.5h, 90m, 2d (d=8h, w=5j)"},
    {"date_field.not_changed", "Date not changed", u8"Date inchangée"},
    {"date_field.type_hint", "tomorrow, fri, +3d, 2026-11-20", u8"tomorrow, fri, +3d, 2026-11-20"},
    {"date_field.time_hint", "14:30", u8"14:30"},
    {"parse.date.preview", "= %s", u8"= %s"},
    {"prefs.site.using", "Using %s", u8"Utilisation de %s"},
    {"gridsearch.query_refused", "Query not applied", u8"Requête non appliquée"},
    {"p4v.fail.title", "Could not open Perforce", u8"Impossible d'ouvrir Perforce"},
    {"p4v.fail.start_p4vc",
     "Could not start p4vc (%s). Set the p4vc executable under Preferences > Connections > Perforce, or install P4V.",
     u8"Impossible de démarrer p4vc (%s). Indiquez l'exécutable p4vc dans Préférences > Connexions > Perforce, ou "
     u8"installez P4V."},
    {"p4v.fail.not_a_path", "P4V was not started: this is not a file path or changelist.",
     u8"P4V n'a pas été lancé : ce n'est ni un chemin de fichier ni une changelist."},
    {"p4v.fail.unsafe_value",
     "The command was not run: this file or changelist has a character in it that would break the command line. Open "
     "the item in P4V yourself.",
     u8"La commande n'a pas été exécutée : ce fichier ou cette liste de modifications contient un caractère qui "
     u8"casserait la ligne de commande. Ouvrez l'élément vous-même dans P4V."},
    {"p4v.fail.batch_path",
     "The command was not run: Windows cannot start this batch file safely from its folder. Use the .exe, or move the "
     "file to a folder without % in its name.",
     u8"La commande n'a pas été exécutée : Windows ne peut pas lancer ce fichier batch sans risque depuis son dossier. "
     u8"Utilisez le .exe, ou déplacez le fichier dans un dossier sans % dans son nom."},
    {"p4v.fail.downloaded",
     "The command was not run: this batch file was downloaded from the internet. If you trust it, open its Properties "
     "in Windows, select Unblock and try again.",
     u8"La commande n'a pas été exécutée : ce fichier batch a été téléchargé depuis Internet. Si vous lui faites "
     u8"confiance, ouvrez ses Propriétés dans Windows, cochez Débloquer et réessayez."},
    {"p4v.fail.line_break",
     "The command was not run: it has a line break in it. Fix the command under Preferences > Connections > Perforce "
     "so it is on one line.",
     u8"La commande n'a pas été exécutée : elle contient un saut de ligne. Corrigez-la dans Préférences > Connexions > "
     u8"Perforce pour qu'elle tienne sur une ligne."},
    {"p4v.fail.parse",
     "The command was not run: it must start with a program, like p4vc.exe timelapse \"{file}\". Fix it under "
     "Preferences > Connections > Perforce.",
     u8"La commande n'a pas été exécutée : elle doit commencer par un programme, par exemple p4vc.exe timelapse "
     u8"\"{file}\". Corrigez-la dans Préférences > Connexions > Perforce."},
    {"p4v.fail.start_custom",
     "Could not start \"%s\". Check the program name in the command under Preferences > Connections > Perforce.",
     u8"Impossible de démarrer « %s ». Vérifiez le nom du programme dans la commande, sous Préférences > Connexions > "
     u8"Perforce."},
    {"p4v.fail.relative_path",
     "The command was not run: \"%s\" is not a full path. Under Preferences > Connections > Perforce, write the whole "
     "path from the drive on, or only the program name.",
     u8"La commande n'a pas été exécutée : « %s » n'est pas un chemin complet. Sous Préférences > Connexions > "
     u8"Perforce, "
     u8"écrivez le chemin entier à partir du lecteur, ou seulement le nom du programme."},
    {"p4v.fail.web",
     "The link in the command could not be opened. Check it under Preferences > Connections > Perforce.",
     u8"Le lien de la commande n'a pas pu être ouvert. Vérifiez-le sous Préférences > Connexions > Perforce."},
    {"p4v.fail.windows_only", "Opening P4V from here only works on Windows.",
     u8"L'ouverture de P4V depuis ici ne fonctionne que sous Windows."},
    {"p4v.fail.generic", "P4V did not start. Check the P4V settings under Preferences > Connections > Perforce.",
     u8"P4V n'a pas démarré. Vérifiez les réglages P4V dans Préférences > Connexions > Perforce."},
    {"openurl.refused.title", "Link not opened", u8"Lien non ouvert"},
    {"openurl.none", "This item has no web address.", u8"Cet élément n'a pas d'adresse web."},
    {"openurl.refused.no_scheme", "\"%s\" needs https:// at the start. Fix the link and try again.",
     u8"« %s » doit commencer par https://. Corrigez le lien et réessayez."},
    {"openurl.refused.scheme", "Links starting with \"%s:\" are not opened. Use an https:// or http:// link.",
     u8"Les liens commençant par « %s: » ne sont pas ouverts. Utilisez un lien https:// ou http://."},
    {"openurl.refused.malformed",
     "This link is not a valid web or email address, so it was not opened. Check the link text.",
     u8"Ce lien n'est pas une adresse web ou e-mail valide, il n'a donc pas été ouvert. Vérifiez le texte du lien."},
    {"openurl.refused.mailto_attach", "This email link asks to attach a file from your computer, so it was not opened.",
     u8"Ce lien e-mail demande de joindre un fichier de votre ordinateur, il n'a donc pas été ouvert."},
    {"openurl.failed", "Windows could not open the link. Copy it and paste it into your browser.",
     u8"Windows n'a pas pu ouvrir le lien. Copiez-le et collez-le dans votre navigateur."},
    {"openurl.failed.generic", "The system could not open the link. Copy it and paste it into your browser.",
     u8"Le système n'a pas pu ouvrir le lien. Copiez-le et collez-le dans votre navigateur."},
    {"offline.conflict.hint.estimate", "An estimate takes a time like 3d or 2h 30m.",
     u8"Une estimation prend une durée comme 3d ou 2h 30m."},
    {"offline.conflict.hint.sprint", "A sprint takes its name or its id.",
     u8"Un sprint prend son nom ou son identifiant."},
    {"offline.conflict.hint.other", "Enter one of this field's own values.",
     u8"Saisissez l'une des valeurs propres à ce champ."},
    {"offline.conflict.mine_unknown", "This value cannot be shown. Use Mine sends it as queued.",
     u8"Cette valeur ne peut pas être affichée. Le bouton Utiliser le mien l'envoie telle quelle."},
    {"offline.conflict.type_or_pick", "Type a value, or pick a side.",
     u8"Saisissez une valeur ou choisissez une version."},
    {"offline.conflict.other_site",
     "This edit belongs to another tracker site. Open a view of that site, then resolve it again.",
     u8"Cette modification appartient à un autre site de suivi. Ouvrez une vue de ce site, puis résolvez-la à "
     u8"nouveau."},
    {"offline.conflict.kept_edit", "The edit is still waiting and your resolution is still here.",
     u8"La modification est toujours en attente et votre résolution est conservée."},
    {"link_gesture.toast.title", "Jira links", u8"Liens Jira"},
    {"link_gesture.toast.pane_failed", "The view for these links could not be opened in a new pane.",
     u8"La vue de ces liens n'a pas pu être ouverte dans un nouveau volet."},
    {"link_gesture.toast.edits_pending",
     "Changes are still being sent to the tracker, so the Jira site was not changed and the links were not opened. "
     "Try again in a moment.",
     u8"Des modifications sont encore en cours d'envoi au tracker : le site Jira n'a pas été changé et les liens "
     u8"n'ont pas été ouverts. Réessayez dans un instant."},
    {"link_gesture.toast.switch_failed",
     "The active Jira site could not be changed, so the view shows the site that was already active.",
     u8"Le site Jira actif n'a pas pu être changé : la vue montre le site qui était déjà actif."},
    {"link_gesture.toast.opened", "Opened %d issue link(s) on %s.", u8"%d lien(s) de ticket ouvert(s) sur %s."},
    {"link_gesture.toast.reused", "Reused the saved view for these links.",
     u8"La vue enregistrée pour ces liens a été réutilisée."},
    {"link_gesture.toast.site_added",
     "Added %s as an additional Jira site that signs in with the first site's account.",
     u8"%s a été ajouté comme site Jira supplémentaire, connecté avec le compte du premier site."},
    {"link_gesture.toast.site_switched", "The active Jira site is now %s, for every Jira pane.",
     u8"Le site Jira actif est maintenant %s, pour tous les volets Jira."},
    {"link_gesture.toast.other_sites", "%d link(s) on other sites were not opened: %s.",
     u8"%d lien(s) vers d'autres sites n'ont pas été ouverts : %s."},
    {"link_gesture.toast.over_cap", "%d more issue key(s) did not fit in one view.",
     u8"%d clé(s) de ticket supplémentaire(s) ne tenaient pas dans une seule vue."},
    {"link_gesture.toast.not_jira", "%d link(s) were not Jira issue links.",
     u8"%d lien(s) n'étaient pas des liens de ticket Jira."},
    {"link_gesture.toast.truncated", "Only the first 64 KiB of the text was read.",
     u8"Seuls les 64 premiers Kio du texte ont été lus."},
    {"link_gesture.toast.url_cap", "Only the first 200 links were read.",
     u8"Seuls les 200 premiers liens ont été lus."},
    {"link_gesture.toast.query_rejected", "%s rejected the query for these links.",
     u8"%s a refusé la requête pour ces liens."},
    {"link_gesture.toast.found", "Jira returned %d of the %d issues asked for on %s.",
     u8"Jira a renvoyé %d des %d tickets demandés sur %s."},
    {"link_gesture.toast.found_none",
     "Jira returned none of the %d issues asked for on %s. Check the site's e-mail and API token in Preferences > "
     "Tracker.",
     u8"Jira n'a renvoyé aucun des %d tickets demandés sur %s. Vérifiez l'e-mail et le jeton d'API du site dans "
     u8"Préférences > Suivi."},
    {"link_gesture.toast.keys_not_opened", "%d issue key(s) were not opened: no project known on this site.",
     u8"%d clé(s) de ticket non ouverte(s) : aucun projet connu sur ce site."},
    {"link_gesture.toast.key_cap", "Only the first 200 issue keys without a link were read.",
     u8"Seules les 200 premières clés de ticket sans lien ont été lues."},
    {"link_gesture.toast.keys_unknown_project",
     "No Jira site you use is known to have the project %s. Open a view of that project once and Smatchet will "
     "know it.",
     u8"Aucun site Jira que vous utilisez n'est connu pour avoir le projet %s. Ouvrez une fois une vue de ce projet "
     u8"et Smatchet le connaîtra."},
    {"link_gesture.toast.keys_unchecked_project",
     "Could not check which Jira site has the project %s (the lookup was not answered). Try again when the tracker "
     "is online.",
     u8"Impossible de vérifier quel site Jira a le projet %s (la recherche n'a pas abouti). Réessayez quand le "
     u8"suivi est en ligne."},
    {"link_gesture.toast.keys_looking_up", "Looking up the project of %s\xE2\x80\xA6", u8"Recherche du projet de %s…"},
    {"link_gesture.toast.title_any", "Issue links", u8"Liens de tickets"},
    {"link_gesture.toast.place_changed",
     "The tracker settings changed in the meantime, so the links were not opened. Try again.",
     u8"Les réglages du suivi ont changé entre-temps, les liens n'ont donc pas été ouverts. Réessayez."},
    {"link_gesture.toast.gap_repository",
     "%d GitHub link(s) were not opened: set the owner and the repository in Preferences > Tracker.",
     u8"%d lien(s) GitHub non ouvert(s) : renseignez le propriétaire et le dépôt dans Préférences > Suivi."},
    {"link_gesture.toast.gap_workspace",
     "%d Linear link(s) were not opened: Smatchet does not know yet which workspace the API key belongs to. Refresh "
     "a Linear view while online, then try again.",
     u8"%d lien(s) Linear non ouvert(s) : Smatchet ne sait pas encore à quel espace de travail appartient la clé "
     u8"d'API. Actualisez une vue Linear en ligne, puis réessayez."},
    {"link_gesture.toast.gap_team", "%d Linear link(s) were not opened: set the team key in Preferences > Tracker.",
     u8"%d lien(s) Linear non ouvert(s) : renseignez la clé de l'équipe dans Préférences > Suivi."},
    {"link_gesture.toast.other_trackers",
     "%d link(s) of another tracker were not opened. To open them, click a pane of that tracker and paste again.",
     u8"%d lien(s) d'un autre outil de suivi non ouvert(s). Pour les ouvrir, cliquez sur un volet de cet outil et "
     u8"collez à nouveau."},
    {"link_gesture.toast.outside",
     "%d link(s) were not opened: they are for another server, repository, workspace or team than the one in "
     "Preferences > Tracker.",
     u8"%d lien(s) non ouvert(s) : ils concernent un autre serveur, dépôt, espace de travail ou équipe que celui de "
     u8"Préférences > Suivi."},
    {"link_gesture.toast.unreadable", "%d link(s) could not be read as an issue link.",
     u8"%d lien(s) n'ont pas pu être lus comme lien de ticket."},
    {"link_gesture.toast.not_issue", "%d link(s) were not links of an issue.",
     u8"%d lien(s) n'étaient pas des liens de ticket."},
    {"link_gesture.toast.account_rejected",
     "%s did not accept the saved account, so the issues could not be read. Check it in Preferences > Tracker.",
     u8"%s n'a pas accepté le compte enregistré, les tickets n'ont donc pas pu être lus. Vérifiez-le dans "
     u8"Préférences > Suivi."},
    {"link_gesture.toast.found_named",
     "%s returned %d of the %d issues asked for. The others do not exist there, or this account may not see them.",
     u8"%s a renvoyé %d des %d tickets demandés. Les autres n'y existent pas, ou ce compte ne peut pas les voir."},
    {"link_gesture.view_name_prefix", "Links: ", u8"Liens : "},
    {"link_gesture.site.title", "Open Jira links", u8"Ouvrir des liens Jira"},
    {"link_gesture.site.host_label", "Site in the link:", u8"Site du lien :"},
    {"link_gesture.site.first_site", "Your first Jira site: %s", u8"Votre premier site Jira : %s"},
    {"link_gesture.site.add_body",
     "Add %s as an additional Jira site that signs in with your first Jira site's account and API key?",
     u8"Ajouter %s comme site Jira supplémentaire, connecté avec le compte et la clé d'API de votre premier site "
     u8"Jira ?"},
    {"link_gesture.site.add_warning",
     "Anyone can create an Atlassian site. Once it is added, all Jira panes switch to %s and edits made there go to "
     "it. You can remove the site in Preferences > Tracker.",
     u8"N'importe qui peut créer un site Atlassian. Une fois ajouté, tous les volets Jira passent à %s et les "
     u8"modifications qui y sont faites lui sont envoyées. Vous pouvez retirer le site dans Préférences > Suivi."},
    {"link_gesture.site.not_cloud",
     "%s is not an Atlassian Cloud site. Smatchet does not send your saved API key to a site it cannot recognise as "
     "Atlassian's. You can add the site by hand in Preferences > Tracker.",
     u8"%s n'est pas un site Atlassian Cloud. Smatchet n'envoie pas votre clé d'API enregistrée à un site qu'il ne "
     u8"peut pas reconnaître comme appartenant à Atlassian. Vous pouvez ajouter le site à la main dans Préférences > "
     u8"Suivi."},
    {"link_gesture.site.first_not_cloud",
     "Your first Jira site is not an Atlassian Cloud site, so its account is not reused for %s. You can give %s its "
     "own e-mail and API token in Preferences > Tracker.",
     u8"Votre premier site Jira n'est pas un site Atlassian Cloud : son compte n'est donc pas réutilisé pour %s. "
     u8"Vous pouvez donner à %s son propre e-mail et son propre jeton d'API dans Préférences > Suivi."},
    {"link_gesture.site.no_first_site",
     "Jira has no first site with a domain, an e-mail and an API token, so there is no account to reuse for %s. Set "
     "Jira up in Preferences > Tracker.",
     u8"Jira n'a pas de premier site avec un domaine, un e-mail et un jeton d'API : il n'y a donc aucun compte à "
     u8"réutiliser pour %s. Configurez Jira dans Préférences > Suivi."},
    {"link_gesture.site.known_inherits",
     "%s has no e-mail and API token of its own and is not an Atlassian Cloud site, so Smatchet does not switch to "
     "it from a link. Give it its own account in Preferences > Tracker.",
     u8"%s n'a pas d'e-mail ni de jeton d'API propres et n'est pas un site Atlassian Cloud : Smatchet n'y bascule "
     u8"donc pas depuis un lien. Donnez-lui son propre compte dans Préférences > Suivi."},
    {"link_gesture.site.ambiguous",
     "%s is set up more than once, or with another port, so Smatchet cannot tell which site the link means. Check "
     "the Jira sites in Preferences > Tracker.",
     u8"%s est configuré plusieurs fois, ou avec un autre port : Smatchet ne peut donc pas savoir quel site le lien "
     u8"désigne. Vérifiez les sites Jira dans Préférences > Suivi."},
    {"link_gesture.btn.copy_host", "Copy host", u8"Copier l'hôte"},
    {"link_gesture.btn.open_prefs", "Open Preferences", u8"Ouvrir les Préférences"},
    {"link_gesture.btn.add_site", "Add site", u8"Ajouter le site"},
    {"link_gesture.auth.title", "Jira did not accept the account", u8"Jira n'a pas accepté le compte"},
    {"link_gesture.auth.body", "%s did not accept the e-mail and API token used for these links.",
     u8"%s n'a pas accepté l'e-mail et le jeton d'API utilisés pour ces liens."},
    {"link_gesture.auth.reused_key",
     "The key reused from your first Jira site was not accepted there. The site's row in Preferences > Tracker takes "
     "its own e-mail and API token.",
     u8"La clé réutilisée de votre premier site Jira n'y a pas été acceptée. La ligne du site dans Préférences > "
     u8"Suivi accepte son propre e-mail et son propre jeton d'API."},
    {"lua.errors_header", "Lua Errors", u8"Erreurs Lua"},
    {"lua.clear_errors", "Clear Errors", u8"Effacer les erreurs"},
    {"field_editor.inline_too_long",
     "Value too long to edit inline — the change will not be "
     "saved (it would truncate the field). Edit it elsewhere.",
     u8"Valeur trop longue pour être modifiée ici — la modification ne sera pas enregistrée (elle tronquerait le "
     u8"champ). Modifiez-la ailleurs."},
    {"longtext.draft_restored", "Restored your unsaved edit from an earlier session.",
     u8"Votre modification non enregistrée d'une session précédente a été restaurée."},
    {"longtext.draft_base_changed",
     "The saved text changed since you started this edit; saving "
     "replaces it with yours.",
     u8"Le texte enregistré a changé depuis le début de cette modification ; enregistrer le remplace par le vôtre."},
    {"longtext.draft_use_saved", "Use saved text", u8"Utiliser le texte enregistré"},
    {"toast.longtext_lossy_title", "Saved with formatting loss", u8"Enregistré avec perte de mise en forme"},
    {"worklog.draft_restored", "Restored your unsaved entry.", u8"Votre saisie non enregistrée a été restaurée."},
    {"worklog.draft_clear", "Clear", u8"Effacer"},
    {"annotate.change_cmd.placeholders", "Placeholders: {cl} {file} {line}", u8"Variables : {cl} {file} {line}"},
    {"annotate.ignore.rule",
     "Hides every frame whose text, function or path contains one of these, for example: Engine/Source, FMemory. "
     "Upper and lower case are the same.",
     u8"Masque chaque appel dont le texte, la fonction ou le chemin contient l'un de ces mots, par exemple : "
     u8"Engine/Source, FMemory. Majuscules et minuscules sont équivalentes."},
    {"annotate.max_frames.range", "1 to 500", u8"1 à 500"},
    {"annotate.remap.duplicate", "A rule below has the same \"from\", so this one does nothing.",
     u8"Une règle plus bas a le même « de » : celle-ci est sans effet."},
    {"annotate.remap.no_from", "Fill in \"from\": this rule does nothing.",
     u8"Remplissez « de » : cette règle est sans effet."},
    {"annotate.remap.undo_remove", "Undo remove", u8"Annuler la suppression"},
    {"annotate.remap.preview", "Preview", u8"Aperçu"},
    {"annotate.remap.preview_no_change", "No rule changes this path.", u8"Aucune règle ne modifie ce chemin."},
    {"grid.welcome.title", "Welcome to Smatchet", u8"Bienvenue dans Smatchet"},
    {"grid.welcome.blurb",
     "Smatchet is a fast desktop grid for your issue tracker. Connect a backend and "
     "your issues appear here.",
     u8"Smatchet est une grille de bureau rapide pour votre outil de suivi des tickets. Connectez un backend et vos "
     u8"tickets s'affichent ici."},
    {"grid.welcome.step",
     "To get started, pick a backend in Preferences > Tracker and "
     "paste its API credentials:",
     u8"Pour commencer, choisissez un backend dans Préférences > Suivi et collez ses identifiants d'API :"},
    {"grid.welcome.open_prefs", "Open Preferences", u8"Ouvrir les Préférences"},
    {"grid.welcome.gate_note", "The rest of the app unlocks once a connection succeeds.",
     u8"Le reste de l'application se déverrouille dès qu'une connexion réussit."},
    {"grid.state.loading", "Loading issues", u8"Chargement des tickets"},
    {"grid.state.loading.detail", "Fetching this view's issues from the backend.",
     u8"Récupération des tickets de cette vue depuis le backend."},
    {"grid.state.error", "Couldn't load issues", u8"Impossible de charger les tickets"},
    {"grid.state.error.retry", "Retry", u8"Réessayer"},
    {"grid.state.error.open_prefs", "Open Preferences", u8"Ouvrir les Préférences"},
    {"grid.state.filter_no_match", "No issues match the filter.", u8"Aucun ticket ne correspond au filtre."},
    {"grid.state.clear_filter", "Clear filter", u8"Effacer le filtre"},
    {"grid.state.no_results", "No issues match this view.", u8"Aucun ticket ne correspond à cette vue."},
    {"grid.state.edit_view", "Edit view...", u8"Modifier la vue..."},
    {"assistant.chat_cleared", "Conversation cleared", u8"Conversation effacée"},
    {"assistant.chat_cleared_body", "Undo brings it back.", u8"Annuler la rétablit."},
    {"assistant.clear_tip", "Clear the conversation. The notification's Undo brings it back.",
     u8"Effacer la conversation. Le bouton Annuler de la notification la rétablit."},
    {"assistant.chat_unread_kept", "Saved messages are kept, because they could not all be read.",
     u8"Les messages enregistrés sont conservés, car ils n'ont pas tous pu être lus."},
    {"assistant.chat_restore_refused", "Conversation not restored", u8"Conversation non rétablie"},
    {"assistant.chat_restore_refused_body", "New messages were added after it was cleared.",
     u8"De nouveaux messages ont été ajoutés après son effacement."},
    {"attachment.thumbnails.loading", "loading thumbnails...", u8"chargement des miniatures..."},
    {"bugreport.crash_dump_warning",
     "%s is uploaded with this report. It contains the crash stack — including "
     "stack memory, which may hold fragments of what you had open. The preview "
     "below shows the report text only, never the dump's contents.",
     u8"%s est envoyé avec ce rapport. Il contient la pile du plantage — y compris la mémoire de la pile, qui peut "
     u8"contenir des fragments de ce que vous aviez ouvert. L'aperçu ci-dessous montre uniquement le texte du rapport, "
     u8"jamais le contenu du vidage."},
    {"comments.draft_restored", "Draft restored from your last session on this issue.",
     u8"Brouillon restauré depuis votre dernière session sur ce ticket."},
    {"pane.backend.picker.tooltip", "Open a new pane on a different tracker backend",
     u8"Ouvrir un nouveau volet sur un autre backend de suivi"},
    {"draft.kept_on_view_change", "The view change closed your new-issue draft. + New Issue brings it back.",
     u8"Le changement de vue a fermé votre brouillon de ticket. + Nouveau ticket le rouvre."},
    {"keybindings.editor.fixedClash", "is also used by", u8"est aussi utilisé par"},
    {"newissue.draft_restored_maybe_created",
     "Restored your unsaved issue. Its last Create may have gone through: check the tracker before "
     "creating it again.",
     u8"Votre ticket non enregistré a été restauré. Sa dernière création a peut-être abouti : vérifiez dans le suivi "
     u8"avant de le créer à nouveau."},
    {"newissue.draft_restored", "Restored your unsaved issue. Cancel discards it.",
     u8"Votre ticket non enregistré a été restauré. Annuler l'abandonne."},
    {"offline.discard.still_queued", "%d edit(s) could not be discarded and are still queued.",
     u8"%d modification(s) n'ont pas pu être abandonnées et sont toujours en file."},
    {"offline.conflict.discarded", "Edit discarded", u8"Modification abandonnée"},
    {"offline.conflict.discarded_body", "Undo puts it back in the offline queue.",
     u8"Annuler la remet dans la file hors ligne."},
    {"offline.conflict.not_requeued", "The edit could not be re-queued. It is still in the queue, as a conflict.",
     u8"La modification n'a pas pu être remise en file. Elle y est toujours, en conflit."},
    {"offline.conflict.working", "Working...", u8"Traitement en cours..."},
    {"offline.conflict.draft_saved",
     "What you typed is saved, also if Smatchet closes. "
     "Open the conflict again to go on with it.",
     u8"Votre saisie est enregistrée, même si Smatchet se ferme. Rouvrez le conflit pour la reprendre."},
    {"offline.conflict.esc_unsaved_kept",
     "Your resolution is not saved. Save it, or click Cancel to come back to it "
     "later: it is kept, also if Smatchet closes.",
     u8"Votre résolution n'est pas enregistrée. Enregistrez-la, ou cliquez sur Annuler pour y revenir plus tard : elle "
     u8"est conservée, même si Smatchet se ferme."},
    {"prefs.tracker.test.fill_field", "Fill in this field first: ", u8"Remplissez d'abord ce champ : "},
    {"prefs.tracker.connect.button", "Connect", u8"Connecter"},
    {"prefs.tracker.connect.tooltip", "Test the connection, then save and sync.",
     u8"Teste la connexion, puis enregistre et synchronise."},
    {"prefs.tracker.test.changed", "Credentials changed since last test.",
     u8"Identifiants modifiés depuis le dernier test."},
    {"tracker.setup.body.connect",
     "1. Pick a backend.  2. Fill in the credentials below.  "
     "3. Press Connect: it tests the connection, then saves and "
     "unlocks the rest of the app.",
     u8"1. Choisissez un backend. 2. Remplissez les identifiants ci-dessous. 3. Appuyez sur Connecter : la connexion "
     u8"est testée, puis les réglages sont enregistrés et le reste de l'application se déverrouille."},
    {"tracker.setup.skip", "Skip for now (read-only)", u8"Passer pour l'instant (lecture seule)"},
    {"toast.tracker_setup_skipped", "Read-only until you connect", u8"Lecture seule jusqu'à la connexion"},
    {"toast.tracker_setup_skipped.body", "Connect from Tools > Preferences > Tracker when you are ready.",
     u8"Connectez-vous depuis Outils > Préférences > Suivi quand vous serez prêt."},
    {"tracker.setup.skip.tooltip",
     "Unlocks the menus for this session; close Preferences to "
     "look around. Nothing is sent to a tracker until you "
     "connect.",
     u8"Déverrouille les menus pour cette session ; fermez les Préférences pour explorer. Rien n'est envoyé à un outil "
     u8"de suivi avant la connexion."},
    {"keybindings.editor.conflictAsk", "%s is used by %s.", u8"%s est utilisé par %s."},
    {"keybindings.editor.conflictReplace", "Replace###kbConflictReplace", u8"Remplacer###kbConflictReplace"},
    {"keybindings.editor.conflictReplaceTip", "Use it here and take it off the other action",
     u8"L'utiliser ici et le retirer de l'autre action"},
    {"keybindings.editor.conflictKeepBoth", "Keep both###kbConflictKeepBoth", u8"Garder les deux###kbConflictKeepBoth"},
    {"keybindings.editor.conflictKeepBothTip", "Both actions run on this combo",
     u8"Les deux actions s'exécutent avec cette combinaison"},
    {"keybindings.editor.conflictCancel", "Cancel###kbConflictCancel", u8"Annuler###kbConflictCancel"},
    {"keybindings.editor.clearedToast", "Shortcut cleared", u8"Raccourci effacé"},
    {"keybindings.editor.clearedToastAll", "Every combo for this action was removed.",
     u8"Toutes les combinaisons de cette action ont été retirées."},
    {"keybindings.editor.clearedToastOne", "The combo was removed.", u8"La combinaison a été retirée."},
    {"keybindings.editor.resetRow", "Reset###kbResetRow", u8"Réinitialiser###kbResetRow"},
    {"keybindings.editor.resetRowTooltip", "Back to the default: %s", u8"Revenir à la valeur par défaut : %s"},
    {"quickcreate.draft_restored_maybe_created",
     "Restored your unsaved issue. Its last Create may have gone "
     "through: check the tracker before creating it again.",
     u8"Votre ticket non enregistré a été restauré. Sa dernière création a peut-être abouti : vérifiez dans le suivi "
     u8"avant de le créer à nouveau."},
    {"quickcreate.draft_saved_by_command",
     "A command saved this issue, for example from a script or a connected program. Read all of it before you create "
     "it.",
     u8"Une commande a enregistré ce ticket, par exemple depuis un script ou un programme connecté. Lisez-le en "
     u8"entier avant de le créer."},
    {"quickcreate.draft_restored", "Restored your unsaved issue.", u8"Votre ticket non enregistré a été restauré."},
    {"quickcreate.draft_clear", "Clear", u8"Effacer"},
    {"toast.undo", "Undo", u8"Annuler"},
    {"toast.undo_key", "Ctrl+Z", u8"Ctrl+Z"},
    {"toolbar.editor.no_such_icon", "No such icon. Pick... lists them.",
     u8"Icône introuvable. Choisir... en affiche la liste."},
    {"whisper.statusBar.transcribing", "◐ Transcribing...", u8"◐ Transcription..."},
    {"whisper.statusBar.transcribingTooltip",
     "Transcribing captured audio — text will appear in the "
     "last-focused input field when done",
     u8"Transcription de l'audio capturé — le texte apparaîtra dans le dernier champ de saisie actif une fois "
     u8"terminée"},
    {"toast.view_restore_refused", "View not restored", u8"Vue non rétablie"},
    {"toast.view_restore_refused_body", "The tracker changed since the view was deleted.",
     u8"L'outil de suivi a changé depuis la suppression de la vue."},
    {"toast.view_restored", "View restored", u8"Vue rétablie"},
    {"whisper.preferences.hotkeyErrorKey",
     "That key cannot be a push-to-talk key. Try a letter, a digit, "
     "an F-key or Space.",
     u8"Cette touche ne peut pas servir à l'appui-pour-parler. Essayez une lettre, un chiffre, une touche F ou "
     u8"Espace."},
    {"whisper.preferences.hotkeyErrorModifiersOnly2",
     "Hold Ctrl, Alt or Win with the key (Shift alone is not enough: "
     "it would fire while typing capitals).",
     u8"Maintenez Ctrl, Alt ou Win avec la touche (Maj seule ne suffit pas : elle se déclencherait en tapant des "
     u8"majuscules)."},
    {"whisper.preferences.hotkeyConflictTaken",
     "Push-to-talk takes this combo: the Shortcuts action \"%s\" will not run.",
     u8"L'appui-pour-parler prend cette combinaison : l'action de raccourci « %s » ne s'exécutera pas."},
    {"whisper.preferences.testMic.button", "Test microphone (3 s)", u8"Tester le microphone (3 s)"},
    {"whisper.preferences.testE2E.button", "Test end-to-end (capture 4 s + transcribe)",
     u8"Test de bout en bout (capture 4 s + transcription)"},
    {"keybindings.fixed.zen_toggle", "Toggle Zen mode", u8"Basculer le mode Zen"},
    {"keybindings.fixed.zen_exit", "Exit Zen mode", u8"Quitter le mode Zen"},
    {"keybindings.fixed.toast_undo", "Undo the action of the newest notification",
     u8"Annuler l'action de la notification la plus récente"},
    {"keybindings.fixed.jira_links_paste", "Open the issue links on the clipboard",
     u8"Ouvrir les liens de tickets du presse-papiers"},
    {"keybindings.fixed.window_close", "Close a small tool window (Annotate, user profile)",
     u8"Fermer une petite fenêtre d'outil (Annoter, profil utilisateur)"},
    {"keybindings.fixed.app_exit", "Quit (standalone app)", u8"Quitter (application autonome)"},
    {"keybindings.fixed.text_select_all", "Select all", u8"Tout sélectionner"},
    {"keybindings.fixed.text_clipboard", "Copy, cut, paste", u8"Copier, couper, coller"},
    {"keybindings.fixed.text_paste_plain", "Paste as plain text", u8"Coller en texte brut"},
    {"keybindings.fixed.text_undo", "Undo, redo", u8"Annuler, rétablir"},
    {"keybindings.fixed.text_word", "Move or delete by word", u8"Se déplacer ou supprimer par mot"},
    {"keybindings.fixed.grid_move", "Move the active cell (Shift grows the range)",
     u8"Déplacer la cellule active (Maj étend la plage)"},
    {"keybindings.fixed.grid_row_ends", "First or last cell of the row", u8"Première ou dernière cellule de la ligne"},
    {"keybindings.fixed.grid_ends", "First or last cell of the grid", u8"Première ou dernière cellule de la grille"},
    {"keybindings.fixed.grid_page", "Move one page", u8"Avancer ou reculer d'une page"},
    {"keybindings.fixed.grid_edge", "Jump to the edge of the column or row (Shift grows the range)",
     u8"Aller au bord de la colonne ou de la ligne (Maj étend la plage)"},
    {"keybindings.fixed.grid_edit", "Edit the active cell", u8"Modifier la cellule active"},
    {"keybindings.fixed.grid_select_all", "Select every row", u8"Sélectionner toutes les lignes"},
    {"keybindings.fixed.grid_select_row", "Select the active cell's row",
     u8"Sélectionner la ligne de la cellule active"},
    {"keybindings.fixed.grid_select_column", "Select the active cell's column",
     u8"Sélectionner la colonne de la cellule active"},
    {"keybindings.fixed.grid_copy", "Copy the selection", u8"Copier la sélection"},
    {"keybindings.fixed.grid_cut", "Cut the selection", u8"Couper la sélection"},
    {"keybindings.fixed.grid_paste", "Paste", u8"Coller"},
    {"keybindings.fixed.grid_fill_down", "Fill down", u8"Recopier vers le bas"},
    {"keybindings.fixed.grid_clear", "Clear the selected cells", u8"Effacer les cellules sélectionnées"},
    {"keybindings.fixed.grid_undo", "Undo a grid edit", u8"Annuler une modification de la grille"},
    {"keybindings.fixed.grid_redo", "Redo a grid edit", u8"Rétablir une modification de la grille"},
    {"keybindings.fixed.grid_clear_selection", "Clear the selection", u8"Effacer la sélection"},
    {"keybindings.fixed.grid_cell_editor", "While editing a text cell: save and move, or drop the change",
     u8"Pendant la modification d'une cellule de texte : enregistrer et se déplacer, ou abandonner la modification"},
    {"keybindings.fixed.grid_chip", "Filter chip: open its list, remove it",
     u8"Pastille de filtre : ouvrir sa liste, la retirer"},
    {"keybindings.fixed.prefs_save", "Save & Sync", u8"Enregistrer et synchroniser"},
    {"keybindings.fixed.prefs_enter", "Test the connection, or go to the first search result",
     u8"Tester la connexion, ou aller au premier résultat de recherche"},
    {"keybindings.fixed.prefs_search_clear", "Clear the settings search", u8"Effacer la recherche dans les réglages"},
    {"keybindings.fixed.views_search", "Pick a view in the search box and open it",
     u8"Choisir une vue dans le champ de recherche et l'ouvrir"},
    {"keybindings.fixed.views_reorder", "Move the focused row", u8"Déplacer la ligne sélectionnée"},
    {"keybindings.fixed.scripts_run", "Run the open script", u8"Exécuter le script ouvert"},
    {"keybindings.fixed.scripts_suggest", "Open the suggestion list", u8"Ouvrir la liste de suggestions"},
    {"keybindings.fixed.annotate_process", "Process the callstack", u8"Traiter la pile d'appels"},
    {"keybindings.fixed.new_issue_create", "Create the issue", u8"Créer le ticket"},
    {"keybindings.fixed.new_issue_preview", "Show or hide the description preview",
     u8"Afficher ou masquer l'aperçu de la description"},
    {"keybindings.fixed.new_issue_attach_paste", "Attach the copied files or image",
     u8"Joindre les fichiers ou l'image copiés"},
    {"keybindings.fixed.new_issue_close", "Leave the field, or close the row",
     u8"Quitter le champ, ou fermer la ligne"},
    {"keybindings.fixed.assistant_send", "Send the message", u8"Envoyer le message"},
    {"keybindings.fixed.assistant_newline", "New line", u8"Nouvelle ligne"},
    {"keybindings.fixed.assistant_stop", "Stop the reply, else leave the box",
     u8"Arrêter la réponse, sinon quitter le champ"},
    {"keybindings.fixed.queue_resolve", "Open the merge-conflict resolver",
     u8"Ouvrir la résolution des conflits de fusion"},
    {"keybindings.fixed.queue_copy", "Copy the selected rows", u8"Copier les lignes sélectionnées"},
    {"keybindings.fixed.palette_nav", "Move through the list", u8"Parcourir la liste"},
    {"keybindings.fixed.palette_run", "Run (Shift+Enter for a destructive command), close",
     u8"Exécuter (Maj+Entrée pour une commande destructive), fermer"},
    {"keybindings.fixed.list_suggest", "Suggestion list: move, accept, close",
     u8"Liste de suggestions : se déplacer, accepter, fermer"},
    {"keybindings.fixed.list_filter", "Column filter list: move, tick, apply, close",
     u8"Liste de filtre de colonne : se déplacer, cocher, appliquer, fermer"},
    {"keybindings.fixed.date_picker", "Previous or next month (Shift: year), first or last day, today",
     u8"Mois précédent ou suivant (Maj : année), premier ou dernier jour, aujourd'hui"},
    {"keybindings.fixed.dialog_submit", "Submit the form", u8"Valider le formulaire"},
    {"keybindings.fixed.dialog_cancel", "Cancel or close", u8"Annuler ou fermer"},
    {"keybindings.fixed.dialog_preview", "Long-text editor and Quick Create: preview",
     u8"Éditeur de texte long et Création rapide : aperçu"},
    {"keybindings.fixed.dialog_attach_paste", "Comments: attach the copied files or image",
     u8"Commentaires : joindre les fichiers ou l'image copiés"},
    {"keybindings.fixed.dialog_mine_theirs", "Merge-conflict resolver: Use Mine, Use Theirs",
     u8"Résolution des conflits de fusion : Utiliser le mien, Utiliser le leur"},
    {"keybindings.scope.anywhere", "Anywhere", u8"Partout"},
    {"keybindings.scope.text_field", "Text fields", u8"Champs de texte"},
    {"keybindings.scope.grid", "Ticket grid", u8"Grille de tickets"},
    {"keybindings.scope.preferences", "Preferences", u8"Préférences"},
    {"keybindings.scope.views_dashboard", "Views dashboard", u8"Tableau de bord des vues"},
    {"keybindings.scope.scripts", "Scripts & Actions", u8"Scripts et actions"},
    {"keybindings.scope.annotate", "Annotate", u8"Annoter"},
    {"keybindings.scope.new_issue_row", "New issue row", u8"Ligne de nouveau ticket"},
    {"keybindings.scope.assistant", "Assistant", u8"Assistant"},
    {"keybindings.scope.offline_queue", "Offline queue", u8"File hors ligne"},
    {"keybindings.scope.command_palette", "Command palette", u8"Palette de commandes"},
    {"keybindings.scope.lists", "Open lists", u8"Listes ouvertes"},
    {"keybindings.scope.date_picker", "Date picker", u8"Sélecteur de date"},
    {"keybindings.scope.dialog", "Dialogs", u8"Boîtes de dialogue"},
    {"prefs.label.description_templates", "Description templates", u8"Modèles de description"},
    {"prefs.label.ui_mode", "UI mode", u8"Mode d'interface"},
    {"prefs.label.mobile_density", "Mobile layout", u8"Disposition mobile"},
    {"prefs.label.mobile_nav_pages", "Bottom navigation", u8"Navigation du bas"},
    {"prefs.label.mobile_home_page", "Home page", u8"Page d'accueil"},
    {"prefs.label.cjk_glyphs", "Show Chinese, Japanese and Korean text",
     u8"Afficher le texte chinois, japonais et coréen"},
    {"prefs.label.vsync", "Enable vsync", u8"Activer la synchronisation verticale"},
    {"prefs.label.gh_pat", "Personal Access Token", u8"Jeton d'accès personnel"},
    {"prefs.label.gh_owner", "Owner", u8"Propriétaire"},
    {"prefs.label.gh_repo", "Repo", u8"Dépôt"},
    {"prefs.label.gh_project_number", "Project number", u8"Numéro de projet"},
    {"prefs.label.gh_inherit", "New issue: inherit fields from last row (GitHub)",
     u8"Nouveau ticket : hériter des champs de la dernière ligne (GitHub)"},
    {"prefs.label.linear_team_key", "Team Key", u8"Clé d'équipe"},
    {"prefs.label.linear_workspace_url", "Workspace URL", u8"URL de l'espace de travail"},
    {"prefs.label.linear_inherit", "New issue: inherit fields from last row (Linear)",
     u8"Nouveau ticket : hériter des champs de la dernière ligne (Linear)"},
    {"prefs.label.notify_enabled", "Notify me when tracked issues change",
     u8"Me prévenir quand les tickets suivis changent"},
    {"prefs.label.notify_interval", "Grid refresh & notify interval (seconds)",
     u8"Intervalle d'actualisation de la grille et de notification (secondes)"},
    {"prefs.label.p4_exe", "p4 executable", u8"Exécutable p4"},
    {"prefs.label.timelapse_cmd", "Timelapse command (optional)", u8"Commande timelapse (facultative)"},
    {"prefs.label.change_cmd", "Changelist command (optional)", u8"Commande de changelist (facultative)"},
    {"prefs.label.path_remaps", "Path remaps", u8"Réécritures de chemins"},
    {"prefs.label.git_repos", "Git commit repos", u8"Dépôts de commits Git"},
    {"prefs.label.production_keyword", "Production group keyword", u8"Mot-clé du groupe de production"},
    {"prefs.label.day_window", "Activity day window", u8"Fenêtre d'activité (jours)"},
    {"prefs.label.max_changes", "Max changes per source", u8"Nombre max. de changements par source"},
    {"prefs.label.vcs_layout", "VCS feed layout", u8"Disposition du flux VCS"},
    {"prefs.label.ai_provider", "AI provider", u8"Fournisseur d'IA"},
    {"prefs.label.openai_api_key", "OpenAI API key", u8"Clé d'API OpenAI"},
    {"prefs.label.openai_model", "OpenAI model", u8"Modèle OpenAI"},
    {"prefs.label.allow_custom_endpoint", "Allow custom endpoint (proxy / gateway)",
     u8"Autoriser un point d'accès personnalisé (proxy / passerelle)"},
    {"prefs.label.anthropic_api_key", "Anthropic API key", u8"Clé d'API Anthropic"},
    {"prefs.label.anthropic_model", "Anthropic model", u8"Modèle Anthropic"},
    {"prefs.label.ollama_model", "Ollama model", u8"Modèle Ollama"},
    {"prefs.label.ollama_base_url", "Ollama base URL", u8"URL de base d'Ollama"},
    {"prefs.label.deepseek_api_key", "DeepSeek API key", u8"Clé d'API DeepSeek"},
    {"prefs.label.deepseek_model", "DeepSeek model", u8"Modèle DeepSeek"},
    {"prefs.label.reasoning_effort", "Default reasoning effort", u8"Effort de raisonnement par défaut"},
    {"prefs.label.agents_md_global", "Global agents.md path", u8"Chemin de l'agents.md global"},
    {"prefs.label.agents_md_project", "Project agents.md path (override)",
     u8"Chemin de l'agents.md du projet (prioritaire)"},
    {"prefs.label.agents_md_discover", "Auto-discover project agents.md (walk up from cwd)",
     u8"Détecter l'agents.md du projet (en remontant depuis le dossier courant)"},
    {"prefs.label.dictation_mode", "Mode", u8"Mode"},
    {"prefs.label.single_click_edit", "Single-click to edit grid cells",
     u8"Modifier les cellules de la grille en un clic"},
    {"prefs.label.row_hover_highlight", "Highlight whole row on hover", u8"Surligner toute la ligne au survol"},
    {"prefs.label.load_parent_issues", "Load parent issues", u8"Charger les tickets parents"},
    {"prefs.label.delta_sync", "Reload only changed issues", u8"Recharger seulement les tickets modifiés"},
    {"prefs.label.long_text_preview", "Open long-text editor in preview mode",
     u8"Ouvrir l'éditeur de texte long en mode aperçu"},
    {"prefs.label.work_log_templates", "Work Log Description Templates",
     u8"Modèles de description de saisie du travail"},
    {"prefs.label.quick_comments", "Grid Right-Click Quick Comments",
     u8"Commentaires rapides du clic droit dans la grille"},
    {"prefs.label.annotate_comments", "Annotate Quick Comments", u8"Commentaires rapides d'Annoter"},
    {"prefs.label.new_issue_templates", "New issue description templates",
     u8"Modèles de description des nouveaux tickets"},
    {"annotate.prefs.ignore_keywords", "Ignore keywords (comma or newline)",
     u8"Mots-clés ignorés (virgule ou saut de ligne)"},
    {"annotate.prefs.cache_size", "Changelist cache size", u8"Taille du cache de changelists"},
    {"annotate.prefs.cache_size_tip", "Max changelist-describe entries cached during annotate (clamped 16..8192).",
     u8"Nombre max. de descriptions de changelist mises en cache pendant l'annotation (limité à 16..8192)."},
    {"annotate.prefs.placeholders", "Placeholders: {file} {line} {cl}", u8"Variables : {file} {line} {cl}"},
    {"annotate.prefs.checking", "Checking...", u8"Vérification..."},
    {"annotate.prefs.path_not_checked", "Could not check this path.", u8"Impossible de vérifier ce chemin."},
    {"annotate.prefs.exe_found", "Found.", u8"Trouvé."},
    {"annotate.prefs.browse", "Browse...", u8"Parcourir..."},
    {"annotate.prefs.callstack_caption", "Callstack from Jira", u8"Pile d'appels depuis Jira"},
    {"annotate.prefs.callstack_help",
     "When set, the callstack buffer is filled from this field for the selected issue when Annotate is shown, when the "
     "selected issue changes, or when you open Annotate for an issue from the grid.",
     u8"Si défini, la zone de pile d'appels est remplie depuis ce champ pour le ticket sélectionné quand Annoter "
     u8"s'affiche, quand le ticket sélectionné change ou quand vous ouvrez Annoter pour un ticket depuis la grille."},
    {"annotate.prefs.callstack_field", "Callstack source field", u8"Champ source de la pile d'appels"},
    {"annotate.prefs.callstack_tip",
     "Choose which Jira field supplies callstack text for the selected issue whenever Annotate is shown or the "
     "selection changes (including opening Annotate from the grid).",
     u8"Choisissez le champ Jira qui fournit la pile d'appels du ticket sélectionné chaque fois qu'Annoter s'affiche "
     u8"ou que la sélection change (y compris en ouvrant Annoter depuis la grille)."},
    {"annotate.prefs.before_cl_caption", "Before changelist (Jira)", u8"Avant la changelist (Jira)"},
    {"annotate.prefs.before_cl_help",
     "When set, opening Annotate on an issue fills \"Before changelist\" from this field (digits only). Autoselect "
     "matches a field named \"Last Found CL\".",
     u8"Si défini, ouvrir Annoter sur un ticket remplit « Avant la changelist » depuis ce champ (chiffres uniquement). "
     u8"La sélection automatique cherche un champ nommé « Last Found CL »."},
    {"annotate.prefs.before_cl_field", "Before-changelist field", u8"Champ « Avant la changelist »"},
    {"annotate.prefs.before_cl_tip",
     "Jira field whose value pre-fills Before changelist when Annotate opens on an issue.",
     u8"Champ Jira dont la valeur préremplit « Avant la changelist » quand Annoter s'ouvre sur un ticket."},
    {"annotate.prefs.last_occ_caption", "Last occurrences date (Jira)", u8"Date des dernières occurrences (Jira)"},
    {"annotate.prefs.last_occ_help",
     "When set, opening Annotate on an issue pre-fills the \"or day\" date from this field (ISO or parseable date). "
     "Otherwise the date stays empty. Autoselect matches \"Last Occurrences\" or \"Last Occurances\".",
     u8"Si défini, ouvrir Annoter sur un ticket préremplit la date « ou jour » depuis ce champ (date ISO ou reconnue). "
     u8"Sinon, la date reste vide. La sélection automatique cherche « Last Occurrences » ou « Last Occurances »."},
    {"annotate.prefs.last_occ_field", "Last-occurrences date field", u8"Champ de date des dernières occurrences"},
    {"annotate.prefs.last_occ_tip",
     "Jira date field used to seed the Before-changelist day picker when Annotate opens.",
     u8"Champ de date Jira qui initialise le sélecteur de jour « Avant la changelist » quand Annoter s'ouvre."},
    {"annotate.prefs.path_remaps_help",
     "Rewrite source-path prefixes before resolving callstack frames. Longest matching prefix wins; add rules in any "
     "order.",
     u8"Réécrit les préfixes des chemins source avant de résoudre la pile d'appels. Le plus long préfixe correspondant "
     u8"l'emporte ; ajoutez les règles dans n'importe quel ordre."},
    {"annotate.prefs.remap_from", "from", u8"de"},
    {"annotate.prefs.remap_to", "to", u8"vers"},
    {"annotate.prefs.remap_add", "Add path remap", u8"Ajouter une réécriture de chemin"},
    {"annotate.prefs.color_info", "Status info", u8"Statut : information"},
    {"annotate.prefs.color_error", "Status error", u8"Statut : erreur"},
    {"annotate.prefs.color_warning", "Status warning", u8"Statut : avertissement"},
    {"annotate.prefs.color_find", "Find highlight", u8"Surlignage de recherche"},
    {"annotate.prefs.color_disabled", "Text disabled", u8"Texte désactivé"},
    {"annotate.prefs.color_import", "Import existing", u8"Import existant"},
    {"annotate.prefs.color_cl_title", "CL tooltip title", u8"Titre de l'infobulle de CL"},
};

std::mutex& LocalizationMutex() {
    static std::mutex m;
    return m;
}

std::string& CurrentLanguageRef() {
    static std::string lang = "en-US";
    return lang;
}

std::unordered_map<std::string, std::string>& OverridesRef() {
    static std::unordered_map<std::string, std::string> overrides;
    return overrides;
}

std::unordered_set<std::string>& MissingKeysRef() {
    static std::unordered_set<std::string> missing;
    return missing;
}

const std::unordered_map<std::string, const TranslationEntry*>& EntriesByKey() {
    static std::unordered_map<std::string, const TranslationEntry*> map;
    if (map.empty()) {
        for (const TranslationEntry& entry : kEntries) {
            map[entry.Key] = &entry;
        }
    }
    return map;
}

const std::unordered_map<std::string, const TranslationEntry*>& EntriesByEnglish() {
    static std::unordered_map<std::string, const TranslationEntry*> map;
    if (map.empty()) {
        for (const TranslationEntry& entry : kEntries) {
            if (!entry.English || !*entry.English) {
                continue;
            }
            // First entry wins so common aliases like "Save" stay stable.
            map.emplace(entry.English, &entry);
        }
    }
    return map;
}

std::string TrimAscii(std::string s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\n' || s.front() == '\r')) {
        s.erase(s.begin());
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\n' || s.back() == '\r')) {
        s.pop_back();
    }
    return s;
}

const char* StoreTempString(std::string value) {
    static thread_local std::vector<std::string> ring(512);
    static thread_local std::size_t index = 0;
    ring[index] = std::move(value);
    const char* result = ring[index].c_str();
    index = (index + 1) % ring.size();
    return result;
}

// CPP_CODE_AUDIT.md #25: return override strings through StoreTempString (a copy into a
// thread-local ring) instead of `overrideIt->second.c_str()` — a pointer straight into
// OverridesRef()'s map. The caller (T() / TranslateSource()) reads the returned pointer
// AFTER releasing LocalizationMutex(); SetLanguage() -> SwitchLanguageLocked() ->
// OverridesRef().clear() destroys the strings the map owned, so a raw pointer into the
// map dangles the moment a language switch races the caller's read.
const char* TranslateEntryLocked(const TranslationEntry& entry, const char* fallback) {
    const auto& overrides = OverridesRef();
    auto overrideIt = overrides.find(entry.Key);
    if (overrideIt != overrides.end()) {
        return StoreTempString(overrideIt->second);
    }
    if (entry.English) {
        overrideIt = overrides.find(entry.English);
        if (overrideIt != overrides.end()) {
            return StoreTempString(overrideIt->second);
        }
    }
    if (CurrentLanguageRef() == "fr-FR" && entry.French && entry.French[0] != '\0') {
        return entry.French;
    }
    return fallback ? fallback : (entry.English ? entry.English : "");
}

// Call after SwitchLanguageLocked, which drops the previous language's overrides.
void LoadOverridesLocked(const std::string& language) {
    const std::string path = ConfigManager::GetRuntimeAssetDirectory() + "Locales/" + language + ".json";
    const nlohmann::json root = ConfigManager::LoadJsonFile(path);
    if (!root.is_object()) {
        return;
    }
    const std::string declaredLocale = SmatchetLocalization::NormalizeLanguageCode(root.value("locale", language));
    if (declaredLocale != language) {
        LOG_WARN("Localization: ignoring override file '%s' with locale '%s' while language is '%s'.", path.c_str(),
                 declaredLocale.c_str(), language.c_str());
        return;
    }
    if (!root.contains("strings") || !root["strings"].is_object()) {
        return;
    }
    for (auto it = root["strings"].begin(); it != root["strings"].end(); ++it) {
        if (it.value().is_string()) {
            OverridesRef()[it.key()] = it.value().get<std::string>();
        }
    }
    LOG_INFO("Localization: loaded %zu override strings from '%s'.", OverridesRef().size(), path.c_str());
}

std::string JoinWithStableId(const char* translated, const char* stableId, const char* separator) {
    if (!translated) {
        translated = "";
    }
    if (!stableId || stableId[0] == '\0') {
        return translated;
    }
    std::string out(translated);
    out += separator;
    out += stableId;
    return out;
}

const char* BuildLabelFromSource(const char* label, bool windowTitle) {
    if (!label) {
        return "";
    }

    const std::string original(label);
    const std::size_t triple = original.find("###");
    const std::size_t doubleHash = (triple == std::string::npos) ? original.find("##") : std::string::npos;
    const std::size_t split = triple != std::string::npos ? triple : doubleHash;
    const std::string visible = split == std::string::npos ? original : original.substr(0, split);
    const std::string suffix = split == std::string::npos ? std::string() : original.substr(split);

    if (visible.empty()) {
        return label;
    }

    const char* translated = SmatchetLocalization::TranslateSource(visible.c_str());
    if (std::strcmp(translated, visible.c_str()) == 0) {
        return label;
    }

    if (!suffix.empty()) {
        return StoreTempString(std::string(translated) + suffix);
    }
    return StoreTempString(JoinWithStableId(translated, visible.c_str(), windowTitle ? "###" : "##"));
}

} // namespace

namespace SmatchetLocalization {

const std::vector<LanguageInfo>& AvailableLanguages() {
    static const std::vector<LanguageInfo> languages = {{"en-US", "English"}, {"fr-FR", u8"Français"}};
    return languages;
}

std::string NormalizeLanguageCode(const std::string& code) {
    const std::string normalized = ToLowerAsciiCopy(TrimAscii(code));
    if (normalized == "fr" || normalized == "fr-fr" || normalized == "fr_fr") {
        return "fr-FR";
    }
    return "en-US";
}

namespace {
std::uint64_t& LanguageGenerationRef() {
    static std::uint64_t generation = 0; // guarded by LocalizationMutex()
    return generation;
}

void SwitchLanguageLocked(const std::string& normalized) {
    CurrentLanguageRef() = normalized;
    ++LanguageGenerationRef();
    OverridesRef().clear();
    MissingKeysRef().clear();
}
} // namespace

void SetLanguage(const std::string& code) {
    const std::string normalized = NormalizeLanguageCode(code);
    std::lock_guard<std::mutex> lock(LocalizationMutex());
    SwitchLanguageLocked(normalized);
    LoadOverridesLocked(normalized);
}

void SetLanguageWithoutOverrides(const std::string& code) {
    const std::string normalized = NormalizeLanguageCode(code);
    std::lock_guard<std::mutex> lock(LocalizationMutex());
    SwitchLanguageLocked(normalized);
}

std::uint64_t LanguageGeneration() {
    std::lock_guard<std::mutex> lock(LocalizationMutex());
    return LanguageGenerationRef();
}

std::vector<const char*> BuiltInKeys() {
    std::vector<const char*> keys;
    keys.reserve(sizeof(kEntries) / sizeof(kEntries[0]));
    for (const TranslationEntry& entry : kEntries) {
        keys.push_back(entry.Key);
    }
    return keys;
}

const char* T(const char* key, const char* englishFallback) {
    if (!key || key[0] == '\0') {
        return englishFallback ? englishFallback : "";
    }
    std::lock_guard<std::mutex> lock(LocalizationMutex());
    const auto& overrides = OverridesRef();
    auto overrideIt = overrides.find(key);
    if (overrideIt != overrides.end()) {
        // CPP_CODE_AUDIT.md #25: copy via StoreTempString — see TranslateEntryLocked's
        // doc comment for why a raw pointer into `overrides` can't outlive this lock.
        return StoreTempString(overrideIt->second);
    }
    const auto& byKey = EntriesByKey();
    auto entryIt = byKey.find(key);
    if (entryIt != byKey.end()) {
        return TranslateEntryLocked(*entryIt->second, englishFallback);
    }
    if (CurrentLanguageRef() != "en-US" && MissingKeysRef().insert(key).second) {
        LOG_WARN("Localization: missing translation key '%s'.", key);
    }
    return englishFallback ? englishFallback : "";
}

const char* TranslateSource(const char* englishSource) {
    if (!englishSource) {
        return "";
    }
    std::lock_guard<std::mutex> lock(LocalizationMutex());
    const auto& overrides = OverridesRef();
    auto overrideIt = overrides.find(englishSource);
    if (overrideIt != overrides.end()) {
        // CPP_CODE_AUDIT.md #25: copy via StoreTempString — see TranslateEntryLocked's
        // doc comment for why a raw pointer into `overrides` can't outlive this lock.
        return StoreTempString(overrideIt->second);
    }
    const auto& byEnglish = EntriesByEnglish();
    auto entryIt = byEnglish.find(englishSource);
    if (entryIt != byEnglish.end()) {
        return TranslateEntryLocked(*entryIt->second, englishSource);
    }
    return englishSource;
}

const char* Label(const char* key, const char* englishFallback, const char* stableId) {
    return StoreTempString(JoinWithStableId(T(key, englishFallback), stableId, "##"));
}

const char* WindowTitle(const char* key, const char* englishFallback, const char* stableId) {
    return StoreTempString(JoinWithStableId(T(key, englishFallback), stableId, "###"));
}

const char* LabelFromSource(const char* label) { return BuildLabelFromSource(label, false); }

const char* WindowTitleFromSource(const char* title) { return BuildLabelFromSource(title, true); }

// The conversion-specifier guard (ConversionSpecifiers / FormatSpecifiersMatch) lives
// in the header-only smatchet::l10n unit (SmatchetLocalizationFormatGuard.h) so it can
// be unit- and fuzz-tested in isolation; SECURITY_AUDIT.md #1 / CPP_CODE_AUDIT.md #7.
using smatchet::l10n::FormatSpecifiersMatch;

namespace {

// SECURITY: a locale override (Locales/<lang>.json) is attacker-influenceable. It may serve as a printf-family format
// only when its conversion-specifier sequence is identical to the trusted English literal the caller passed; otherwise
// a crafted override (e.g. "%s %s %n") would read/write varargs that don't exist. On a mismatch the English literal is
// returned, which the caller's varargs always match. That guarantee is what SMATCHET_FORMAT_ARG tells the compiler.
SMATCHET_FORMAT_ARG(2)
const char* TrustedFormat(const char* translated, const char* english) {
    return translated == english || FormatSpecifiersMatch(translated, english) ? translated : english;
}

} // namespace

const char* TranslateSourceAsFormat(const char* englishSource) {
    if (!englishSource) {
        return "";
    }
    return TrustedFormat(TranslateSource(englishSource), englishSource);
}

const char* Format(const char* key, const char* englishFallbackFmt, ...) {
    const char* const fmt = TrustedFormat(T(key, englishFallbackFmt), englishFallbackFmt);

    va_list args;
    va_start(args, englishFallbackFmt);
    va_list argsCopy;
    va_copy(argsCopy, args);
    int needed = std::vsnprintf(nullptr, 0, fmt, argsCopy);
    va_end(argsCopy);
    if (needed < 0) {
        char fallback[4096];
        std::vsnprintf(fallback, sizeof(fallback), fmt, args);
        va_end(args);
        return StoreTempString(fallback);
    }
    std::vector<char> buf(static_cast<std::size_t>(needed) + 1);
    std::vsnprintf(buf.data(), buf.size(), fmt, args);
    va_end(args);
    return StoreTempString(std::string(buf.data()));
}

} // namespace SmatchetLocalization
