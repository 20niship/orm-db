-- dialect: sqlite
--> statement-breakpoint
CREATE TABLE "Account" (
  "id" INTEGER PRIMARY KEY AUTOINCREMENT,
  "email" VARCHAR(128) NOT NULL,
  "name" VARCHAR(64) NOT NULL,
  "age" INTEGER NOT NULL DEFAULT 0,
  "active" INTEGER NOT NULL,
  "big" INTEGER NOT NULL,
  "score" REAL NOT NULL,
  "bio" TEXT,
  "avatar" BLOB NOT NULL,
  "created_at" TEXT NOT NULL,
  "local_at" TEXT NOT NULL,
  "birthday" TEXT NOT NULL,
  "alarm" TEXT NOT NULL,
  "role" TEXT NOT NULL,
  "balance" INTEGER NOT NULL,
  "public_id" TEXT NOT NULL,
  "settings" TEXT,
  "code" INTEGER,
  "invited_by" INTEGER,
  CONSTRAINT "fk_Account_invited_by" FOREIGN KEY ("invited_by") REFERENCES "Account" ("code") ON DELETE SET NULL,
  CONSTRAINT "ck_Account_role" CHECK ("role" IN ('member', 'admin')),
  CONSTRAINT "ck_Account_settings" CHECK ("settings" IS NULL OR json_valid("settings"))
)
--> statement-breakpoint
CREATE INDEX "ix_Account_name_age" ON "Account" ("name", "age")
--> statement-breakpoint
CREATE UNIQUE INDEX "uq_Account_code" ON "Account" ("code")
--> statement-breakpoint
CREATE UNIQUE INDEX "uq_Account_email" ON "Account" ("email")
--> statement-breakpoint
CREATE TABLE "Article" (
  "id" INTEGER PRIMARY KEY AUTOINCREMENT,
  "author_id" INTEGER NOT NULL,
  "title" VARCHAR(128) NOT NULL,
  "state" TEXT DEFAULT 'draft',
  CONSTRAINT "fk_Article_author_id" FOREIGN KEY ("author_id") REFERENCES "Account" ("id") ON DELETE CASCADE
)
--> statement-breakpoint
CREATE INDEX "ix_Article_author_id" ON "Article" ("author_id")
--> statement-breakpoint
CREATE UNIQUE INDEX "uq_Article_author_id_title" ON "Article" ("author_id", "title")
--> statement-breakpoint
CREATE TABLE "Label" (
  "id" INTEGER NOT NULL,
  "name" VARCHAR(64) NOT NULL,
  PRIMARY KEY ("id")
)
--> statement-breakpoint
CREATE UNIQUE INDEX "uq_Label_name" ON "Label" ("name")
--> statement-breakpoint
CREATE TABLE "ArticleLabel" (
  "article_id" INTEGER NOT NULL,
  "label_id" INTEGER NOT NULL,
  PRIMARY KEY ("article_id", "label_id"),
  CONSTRAINT "fk_ArticleLabel_article_id" FOREIGN KEY ("article_id") REFERENCES "Article" ("id") ON DELETE CASCADE,
  CONSTRAINT "fk_ArticleLabel_label_id" FOREIGN KEY ("label_id") REFERENCES "Label" ("id") ON DELETE CASCADE
)
