// Opaque local store snapshot. GPL-2.0-or-later.
#ifndef STORE_BACKUP_H
#define STORE_BACKUP_H
int store_backup_before_store_mutation(const char *from, const char *to);
int store_backup_is_store(const char *path);       // 1 = a stores.json path (no snapshot taken)
#endif
