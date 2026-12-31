-- dialect: mysql
--> statement-breakpoint
CREATE TABLE `Account` (
  `id` BIGINT NOT NULL AUTO_INCREMENT PRIMARY KEY,
  `email` VARCHAR(128) NOT NULL,
  `name` VARCHAR(64) NOT NULL,
  `age` INT NOT NULL DEFAULT 0,
  `active` BOOLEAN NOT NULL,
  `big` BIGINT NOT NULL,
  `score` DOUBLE NOT NULL,
  `bio` LONGTEXT,
  `avatar` LONGBLOB NOT NULL,
  `created_at` DATETIME(6) NOT NULL,
  `local_at` DATETIME(6) NOT NULL,
  `birthday` DATE NOT NULL,
  `alarm` TIME(6) NOT NULL,
  `role` VARCHAR(255) CHARACTER SET utf8mb4 COLLATE utf8mb4_bin NOT NULL,
  `balance` DECIMAL(12, 2) NOT NULL,
  `public_id` CHAR(36) NOT NULL,
  `settings` JSON,
  `code` BIGINT,
  `invited_by` BIGINT,
  CONSTRAINT `ck_Account_role` CHECK (`role` IN ('member', 'admin'))
)
--> statement-breakpoint
CREATE INDEX `ix_Account_name_age` ON `Account` (`name`, `age`)
--> statement-breakpoint
CREATE UNIQUE INDEX `uq_Account_code` ON `Account` (`code`)
--> statement-breakpoint
CREATE UNIQUE INDEX `uq_Account_email` ON `Account` (`email`)
--> statement-breakpoint
ALTER TABLE `Account` ADD CONSTRAINT `fk_Account_invited_by` FOREIGN KEY (`invited_by`) REFERENCES `Account` (`code`) ON DELETE SET NULL
--> statement-breakpoint
CREATE TABLE `Article` (
  `id` BIGINT NOT NULL AUTO_INCREMENT PRIMARY KEY,
  `author_id` BIGINT NOT NULL,
  `title` VARCHAR(128) NOT NULL,
  `state` VARCHAR(255) DEFAULT 'draft',
  CONSTRAINT `fk_Article_author_id` FOREIGN KEY (`author_id`) REFERENCES `Account` (`id`) ON DELETE CASCADE
)
--> statement-breakpoint
CREATE INDEX `ix_Article_author_id` ON `Article` (`author_id`)
--> statement-breakpoint
CREATE UNIQUE INDEX `uq_Article_author_id_title` ON `Article` (`author_id`, `title`)
--> statement-breakpoint
CREATE TABLE `Label` (
  `id` BIGINT NOT NULL,
  `name` VARCHAR(64) NOT NULL,
  PRIMARY KEY (`id`)
)
--> statement-breakpoint
CREATE UNIQUE INDEX `uq_Label_name` ON `Label` (`name`)
--> statement-breakpoint
CREATE TABLE `ArticleLabel` (
  `article_id` BIGINT NOT NULL,
  `label_id` BIGINT NOT NULL,
  PRIMARY KEY (`article_id`, `label_id`),
  CONSTRAINT `fk_ArticleLabel_article_id` FOREIGN KEY (`article_id`) REFERENCES `Article` (`id`) ON DELETE CASCADE,
  CONSTRAINT `fk_ArticleLabel_label_id` FOREIGN KEY (`label_id`) REFERENCES `Label` (`id`) ON DELETE CASCADE
)
