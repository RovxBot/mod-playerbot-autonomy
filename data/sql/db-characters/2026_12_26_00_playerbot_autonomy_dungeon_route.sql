-- Immutable dungeon selection, independent of the mutable execution receipt.
-- Existing operations retain a zero/unknown route and may only reconcile.
-- Keep this table on rollback and drain operations before downgrading.
CREATE TABLE IF NOT EXISTS playerbot_autonomy_dungeon_route (
    operation_id BIGINT UNSIGNED NOT NULL PRIMARY KEY,
    profile_version INT UNSIGNED NOT NULL,
    profile_id INT UNSIGNED NOT NULL,
    map_id INT UNSIGNED NOT NULL,
    realm_expansion INT UNSIGNED NOT NULL,
    required_encounters INT UNSIGNED NOT NULL,
    CONSTRAINT chk_autonomy_dungeon_route CHECK (
        (profile_version=0 AND profile_id=0 AND map_id=0 AND realm_expansion=0 AND required_encounters=0)
        OR (operation_id>0 AND profile_version=1 AND profile_id=1 AND map_id=389 AND realm_expansion<=1 AND required_encounters=0)
        OR (operation_id>0 AND profile_version=2 AND map_id>0 AND profile_id=map_id AND realm_expansion<=1 AND required_encounters>0)
    )
) ENGINE=InnoDB;

-- The schema receipt prevents replay from inventing a route for a missing new
-- operation. A lost/corrupt route after migration is a protected read failure.
INSERT IGNORE INTO playerbot_autonomy_dungeon_route
 (operation_id,profile_version,profile_id,map_id,realm_expansion,required_encounters)
SELECT operation_id,0,0,0,0,0 FROM playerbot_autonomy_operation
WHERE NOT EXISTS (SELECT 1 FROM playerbot_autonomy_dungeon_route WHERE operation_id=0);
INSERT IGNORE INTO playerbot_autonomy_dungeon_route VALUES (0,0,0,0,0,0);
