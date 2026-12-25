// SPDX-License-Identifier: GPL-2.0-only
/*
 * Cryptographic API wrapper for LZ4KDR (ZRAM).
 * Uses kmalloc() for the 2KB hash table (avoids per-CPU vmalloc TLB pressure).
 */

#include <linux/init.h>
#include <linux/module.h>
#include <linux/crypto.h>
#include <linux/slab.h>
#include <linux/lz4kdr.h>
#include <crypto/algapi.h>

struct lz4kdr_ctx {
	void *ht;
};

static int lz4kdr_init(struct crypto_tfm *tfm)
{
	struct lz4kdr_ctx *ctx = crypto_tfm_ctx(tfm);

	ctx->ht = kmalloc(lz4kdr_encode_state_bytes_min(), GFP_KERNEL);
	if (!ctx->ht)
		return -ENOMEM;

	return 0;
}

static void lz4kdr_exit(struct crypto_tfm *tfm)
{
	struct lz4kdr_ctx *ctx = crypto_tfm_ctx(tfm);

	kfree(ctx->ht);
}

static int lz4kdr_compress_crypto(struct crypto_tfm *tfm, const u8 *src,
				  unsigned int slen, u8 *dst, unsigned int *dlen)
{
	struct lz4kdr_ctx *ctx = crypto_tfm_ctx(tfm);
	int ret;

	ret = lz4kdr_encode(ctx->ht, src, dst, slen, *dlen, 0);
	if (ret <= 0)
		return -EINVAL;

	*dlen = ret;
	return 0;
}

static int lz4kdr_decompress_crypto(struct crypto_tfm *tfm, const u8 *src,
				    unsigned int slen, u8 *dst, unsigned int *dlen)
{
	int ret;

	ret = lz4kdr_decode(src, dst, slen, *dlen);
	if (ret <= 0)
		return -EINVAL;

	*dlen = ret;
	return 0;
}

static struct crypto_alg alg_lz4kdr = {
	.cra_name		= "lz4kdr",
	.cra_driver_name	= "lz4kdr-generic",
	.cra_flags		= CRYPTO_ALG_TYPE_COMPRESS,
	.cra_ctxsize		= sizeof(struct lz4kdr_ctx),
	.cra_module		= THIS_MODULE,
	.cra_init		= lz4kdr_init,
	.cra_exit		= lz4kdr_exit,
	.cra_u			= {
		.compress = {
			.coa_compress	= lz4kdr_compress_crypto,
			.coa_decompress	= lz4kdr_decompress_crypto,
		}
	}
};

static int __init lz4kdr_mod_init(void)
{
	return crypto_register_alg(&alg_lz4kdr);
}

static void __exit lz4kdr_mod_fini(void)
{
	crypto_unregister_alg(&alg_lz4kdr);
}

module_init(lz4kdr_mod_init);
module_exit(lz4kdr_mod_fini);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("LZ4KDR Compression Algorithm");
MODULE_ALIAS_CRYPTO("lz4kdr");
