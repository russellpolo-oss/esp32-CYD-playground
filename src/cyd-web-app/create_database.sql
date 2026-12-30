CREATE DATABASE cyd_repository
    CHARACTER SET utf8mb4
    COLLATE utf8mb4_unicode_ci;

CREATE USER 'cyd_repo_user'@'localhost'
    IDENTIFIED BY 'REPLACE_WITH_A_LONG_DATABASE_PASSWORD';

-- CREATE lets index.php add the tables for devices when they are first needed
GRANT SELECT, INSERT, UPDATE, DELETE, CREATE
    ON cyd_repository.*
    TO 'cyd_repo_user'@'localhost';

FLUSH PRIVILEGES;

USE cyd_repository;

CREATE TABLE cyd_apps (
    id              BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    app_key         VARCHAR(64) NOT NULL,
    name            VARCHAR(160) NOT NULL,
    board           VARCHAR(100) NOT NULL,
    created_at      TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP,
    updated_at      TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP
                    ON UPDATE CURRENT_TIMESTAMP,
    PRIMARY KEY (id),
    UNIQUE KEY uq_cyd_apps_app_key (app_key)
) ENGINE=InnoDB;

CREATE TABLE cyd_releases (
    id              BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    app_id          BIGINT UNSIGNED NOT NULL,
    version         VARCHAR(64) NOT NULL,
    release_date    VARCHAR(40) NULL,
    manifest_json   MEDIUMTEXT NOT NULL,
    created_at      TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP,
    PRIMARY KEY (id),
    UNIQUE KEY uq_cyd_release_version (app_id, version),
    KEY ix_cyd_release_created (app_id, created_at),
    CONSTRAINT fk_cyd_release_app
        FOREIGN KEY (app_id) REFERENCES cyd_apps(id)
        ON DELETE RESTRICT
) ENGINE=InnoDB;

CREATE TABLE cyd_artifacts (
    id              BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    release_id      BIGINT UNSIGNED NOT NULL,
    artifact_key    VARCHAR(64) NOT NULL,
    original_name   VARCHAR(255) NOT NULL,
    mime_type       VARCHAR(127) NOT NULL,
    byte_size       BIGINT UNSIGNED NOT NULL,
    sha256          CHAR(64) NOT NULL,
    signature       VARCHAR(128) NULL,
    content         LONGBLOB NOT NULL,
    created_at      TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP,
    PRIMARY KEY (id),
    UNIQUE KEY uq_cyd_release_artifact (release_id, artifact_key),
    CONSTRAINT fk_cyd_artifact_release
        FOREIGN KEY (release_id) REFERENCES cyd_releases(id)
        ON DELETE CASCADE
) ENGINE=InnoDB;
