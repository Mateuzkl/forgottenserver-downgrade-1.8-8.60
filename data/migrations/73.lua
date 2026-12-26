function onUpdateDatabase()
    logMigration("> Updating database to version 74 (Social)")
    return db.query([[
        CREATE TABLE IF NOT EXISTS social_profiles (
            player_id INT NOT NULL PRIMARY KEY,
            privacy CHAR(12) NOT NULL DEFAULT '000000000000',
            badges CHAR(4) NOT NULL DEFAULT '0000',
            FOREIGN KEY (player_id) REFERENCES players(id) ON DELETE CASCADE
        ) ENGINE=InnoDB
    ]]) and db.query([[
        CREATE TABLE IF NOT EXISTS social_links (
            first_id INT NOT NULL,
            second_id INT NOT NULL,
            sender INT NOT NULL,
            accepted TINYINT NOT NULL DEFAULT 0,
            first_group TINYINT NOT NULL DEFAULT 2,
            second_group TINYINT NOT NULL DEFAULT 2,
            created INT UNSIGNED NOT NULL,
            PRIMARY KEY (first_id, second_id),
            FOREIGN KEY (first_id) REFERENCES players(id) ON DELETE CASCADE,
            FOREIGN KEY (second_id) REFERENCES players(id) ON DELETE CASCADE
        ) ENGINE=InnoDB
    ]])
end
