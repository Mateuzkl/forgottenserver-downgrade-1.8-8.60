function onUpdateDatabase()
	logMigration("> Updating database to version 76 (unjustified kills by day, week and month)")
	-- Starts empty: player_deaths keeps only the last deaths of each victim, by name.
	return db.query([[CREATE TABLE IF NOT EXISTS `player_unjustified_kills` (
		  `id` bigint unsigned NOT NULL,
		  `world_id` smallint unsigned NOT NULL DEFAULT 1,
		  `killer_id` int NOT NULL,
		  `victim_id` int NOT NULL,
		  `time` bigint NOT NULL,
		  `revenge_until` bigint NOT NULL DEFAULT 0,
		  `avenged_at` bigint NOT NULL DEFAULT 0,
		  PRIMARY KEY (`id`),
		  KEY `idx_unjustified_kills_killer` (`world_id`, `killer_id`, `time`),
		  KEY `idx_unjustified_kills_revenge` (`world_id`, `victim_id`, `killer_id`, `avenged_at`, `revenge_until`),
		  KEY `idx_unjustified_kills_time` (`world_id`, `time`),
		  CONSTRAINT `fk_unjustified_kills_killer` FOREIGN KEY (`killer_id`) REFERENCES `players` (`id`) ON DELETE CASCADE,
		  CONSTRAINT `fk_unjustified_kills_victim` FOREIGN KEY (`victim_id`) REFERENCES `players` (`id`) ON DELETE CASCADE,
		  CONSTRAINT `fk_unjustified_kills_world` FOREIGN KEY (`world_id`) REFERENCES `worlds` (`id`) ON DELETE RESTRICT ON UPDATE CASCADE
		) ENGINE=InnoDB DEFAULT CHARACTER SET=utf8]])
end
