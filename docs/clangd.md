# Исследование clangd

Локальные исходники: llvm-project/clang-tools-extra/clangd/index (установленные LLVM/Clang 23.1.5; checkout 375c313170a3).
* Symbol/SymbolSlab — данные для completion, строки принадлежат slab. SymbolID — усечённый SHA1 от USR. Используем полный USR через clang::index::generateUSRForDecl для устойчивой идентичности.
* SymbolCollector — IndexDataConsumer, фильтрует локальные объявления, специализации, неявные объявления; нужные нам роли доступны непосредственно в Clang Index. Используем публичные заголовки Clang Index и дополняем AST.
* Ref/RefSlab — позиция, тип ссылки, контейнер; Relation — BaseOf и OverriddenBy, без позиции. Наши связи дополнительно содержат типы, аргументы, позицию и достоверность.
* BackgroundIndex/BackgroundIndexLoader/BackgroundIndexStorage — очередь jobs, шардирование по файлам, digest и статический индекс; привязаны к GlobalCompilationDatabase, ThreadsafeFS, SwapIndex. Храним вклад каждой команды TU и отпечатки зависимостей в SQLite, что позволяет удалять устаревшие связи транзакционно.
* Dex — in-memory триграммы, токены scope/type и итераторы; оптимизирован для completion с дополнительной RAM. SQLite предоставляет B-tree и SQL, включая recursive CTE; используем FTS5 с триграммами и индексированные смежности, типизированный API поверх SQL.
* Serialization — версионный RIFF, compressed string table, YAML. Merge — приоритет динамических данных и дедупликация статического/динамического индексов. Используем SQL и JSON LLVM Support.
* IndexDataConsumer — handleDeclOccurrence с SymbolRoleSet, SymbolRelation и ASTNodeInfo, handleMacroOccurrence, initialize/finish. Прямое использование обеспечивает семантику перегрузок, чтения/записи и отношений Clang.
Внутренние API clangd не являются стабильным SDK; зависимость от них не вводится. Clang LibTooling также привязан к версии LLVM, адаптер сосредоточен в indexer.
