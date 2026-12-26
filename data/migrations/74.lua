function onUpdateDatabase()
    logMigration("> Updating database to version 75 (Social invitation identity)")
    -- A retry after ALTER succeeded but before db_version was saved must be safe.
    local r = db.storeQuery([[SELECT COUNT(*) AS n FROM information_schema.columns
        WHERE table_schema=DATABASE() AND table_name='social_links'
          AND column_name='request_id' AND extra='auto_increment']])
    if not r then return false end
    local ready = result.getNumber(r, "n") == 1
    result.free(r)
    return ready or db.query([[ALTER TABLE social_links
        ADD COLUMN request_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT UNIQUE]])
end
