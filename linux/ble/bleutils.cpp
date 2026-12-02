#include <QtGlobal>
#ifdef Q_OS_WIN
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <bcrypt.h>
#else
#include <openssl/aes.h>
#endif
#include "deviceinfo.hpp"
#include "bleutils.h"
#include <QDebug>
#include <QByteArray>
#include <QtEndian>
#include <QCryptographicHash>
#include <cstring> // For memset

BLEUtils::BLEUtils(QObject *parent) : QObject(parent)
{
}

bool BLEUtils::verifyRPA(const QString &address, const QByteArray &irk)
{
    if (address.isEmpty() || irk.isEmpty() || irk.size() != 16)
    {
        return false;
    }

    // Split address into bytes and reverse order
    QStringList parts = address.split(':');
    if (parts.size() != 6)
    {
        return false;
    }

    QByteArray rpa;
    bool ok;
    for (int i = parts.size() - 1; i >= 0; --i)
    {
        rpa.append(static_cast<char>(parts[i].toInt(&ok, 16)));
        if (!ok)
        {
            return false;
        }
    }

    if (rpa.size() != 6)
    {
        return false;
    }

    QByteArray prand = rpa.mid(3, 3);
    QByteArray hash = rpa.left(3);
    QByteArray computedHash = ah(irk, prand);

    return hash == computedHash;
}

bool BLEUtils::isValidIrkRpa(const QByteArray &irk, const QString &rpa)
{
    return verifyRPA(rpa, irk);
}

namespace {
// Single-block AES-128 (ECB). CBC with a zero IV over one block, as used by
// decryptLastBytes(), is the same operation.
bool aes128Block(const unsigned char *key, const unsigned char *in, unsigned char *out, bool encrypt)
{
#ifdef Q_OS_WIN
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_KEY_HANDLE hKey = nullptr;
    bool ok = false;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_AES_ALGORITHM, nullptr, 0) == 0 &&
        BCryptSetProperty(alg, BCRYPT_CHAINING_MODE, (PUCHAR)BCRYPT_CHAIN_MODE_ECB,
                          sizeof(BCRYPT_CHAIN_MODE_ECB), 0) == 0 &&
        BCryptGenerateSymmetricKey(alg, &hKey, nullptr, 0, (PUCHAR)key, 16, 0) == 0)
    {
        ULONG done = 0;
        NTSTATUS st = encrypt
            ? BCryptEncrypt(hKey, (PUCHAR)in, 16, nullptr, nullptr, 0, out, 16, &done, 0)
            : BCryptDecrypt(hKey, (PUCHAR)in, 16, nullptr, nullptr, 0, out, 16, &done, 0);
        ok = st == 0 && done == 16;
    }
    if (hKey)
        BCryptDestroyKey(hKey);
    if (alg)
        BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
#else
    AES_KEY aesKey;
    if (encrypt) {
        if (AES_set_encrypt_key(key, 128, &aesKey) != 0)
            return false;
        AES_encrypt(in, out, &aesKey);
    } else {
        if (AES_set_decrypt_key(key, 128, &aesKey) != 0)
            return false;
        AES_decrypt(in, out, &aesKey);
    }
    return true;
#endif
}
} // namespace

QByteArray BLEUtils::e(const QByteArray &key, const QByteArray &data)
{
    if (key.size() != 16 || data.size() != 16)
    {
        return QByteArray();
    }

    // Prepare key and data (needs to be reversed)
    QByteArray reversedKey(key);
    std::reverse(reversedKey.begin(), reversedKey.end());

    QByteArray reversedData(data);
    std::reverse(reversedData.begin(), reversedData.end());

    unsigned char out[16];
    if (!aes128Block(reinterpret_cast<const unsigned char *>(reversedKey.constData()),
                     reinterpret_cast<const unsigned char *>(reversedData.constData()), out, true))
    {
        return QByteArray();
    }

    // Convert output to QByteArray and reverse it
    QByteArray result(reinterpret_cast<char *>(out), 16);
    std::reverse(result.begin(), result.end());

    return result;
}

QByteArray BLEUtils::ah(const QByteArray &k, const QByteArray &r)
{
    if (r.size() < 3)
    {
        return QByteArray();
    }

    // Pad the random part to 16 bytes
    QByteArray rPadded(16, 0);
    rPadded.replace(0, 3, r.left(3));

    QByteArray encrypted = e(k, rPadded);
    if (encrypted.isEmpty())
    {
        return QByteArray();
    }

    return encrypted.left(3);
}

QByteArray BLEUtils::decryptLastBytes(const QByteArray &data, const QByteArray &key)
{
    if (data.size() < 16 || key.size() != 16)
    {
        qDebug() << "Invalid input: data size < 16 or key size != 16";
        return QByteArray();
    }

    // Extract the last 16 bytes
    QByteArray block = data.right(16);

    // AES-CBC with a zero IV over a single block == AES-ECB decrypt
    unsigned char out[16];
    if (!aes128Block(reinterpret_cast<const unsigned char *>(key.constData()),
                     reinterpret_cast<const unsigned char *>(block.constData()), out, false))
    {
        qDebug() << "AES decryption failed";
        return QByteArray();
    }

    // Convert output to QByteArray (no reversal)
    QByteArray result(reinterpret_cast<char *>(out), 16);

    return result;
}